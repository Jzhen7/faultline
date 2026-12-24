#include "node/node.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace faultline {

static HardState recovered_state(HardState hard) {
#ifdef FAULTLINE_BUG_FORGET_VOTE
    hard.voted_for.reset();
#endif
    return hard;
}

static KvStore load(const std::string& snapshot) {
    std::optional<KvStore> kv = KvStore::deserialize(snapshot);
    if (!kv) throw std::logic_error("snapshot cannot be decoded");
    return std::move(*kv);
}

Node::Node(NodeConfig cfg, Recovered recovered, const Rng& rng, SimTime now)
    : snapshot_every_(cfg.snapshot_every),
      raft_(std::move(cfg.raft), recovered_state(recovered.hard), std::move(recovered.log), rng,
            now, std::move(recovered.snapshot)),
      storage_(recovered.superblock),
      repair_(std::move(recovered.repair)) {
    if (!recovered.damage.empty()) throw std::logic_error("a damaged node must not run");
    if (raft_.snapshot().index > 0) kv_ = load(raft_.snapshot().data);
    applied_ = raft_.snapshot().index;
    durable_term_ = raft_.term();
}

std::vector<Output> Node::start() {
    std::vector<Output> out;
    if (repair_) {
        // Everything this node might say depends on state that only one copy may hold so far.
        saving_ = Batch{{}, 0, true};
        out.emplace_back(std::move(*repair_));
        repair_.reset();
    }
    set_timer(out);
    return out;
}

std::vector<Output> Node::step(SimTime now, const Input& input) {
    std::vector<Output> out;
    if (std::holds_alternative<Tick>(input)) {
        timer_.reset();
        handle(raft_.tick(now), out);
    } else if (const auto* received = std::get_if<Receive>(&input)) {
        handle(raft_.receive(now, received->from, received->msg), out);
    } else if (const auto* request = std::get_if<Request>(&input)) {
        on_request(now, *request, out);
    } else {
        on_disk_complete(out);
    }
    set_timer(out);
    return out;
}

void Node::set_timer(std::vector<Output>& out) {
    const SimTime deadline = raft_.deadline();
    if (timer_ == deadline) return;
    timer_ = deadline;
    out.emplace_back(SetTimer{deadline});
}

void Node::on_disk_complete(std::vector<Output>& out) {
    if (!saving_) throw std::logic_error("no disk operation is outstanding");
    if (std::optional<DiskOp> op = storage_.completed()) {
        out.emplace_back(std::move(*op));
        return;
    }
    ++saved_;
    const uint64_t raft_writes = saving_->raft_writes;
    durable_term_ = std::max(durable_term_, saving_->write.hard.term);
    saving_.reset();
    std::erase_if(held_, [&](Held& held) {
        if (held.batch > saved_) return false;
        out.emplace_back(std::move(held.envelope));
        return true;
    });
    handle(raft_.persisted(raft_writes), out);
    maybe_snapshot(out);
    write_batch(out);
}

void Node::on_request(SimTime now, const Request& request, std::vector<Output>& out) {
    if (raft_.role() != Role::Leader) {
        out.emplace_back(redirect(request));
    } else if (request.op.type == OpType::Get) {
        const uint64_t id = ++next_read_;
        reads_[id] = request;
        handle(raft_.read(now, id), out);
    } else {
        // Duplicates may be proposed again. The state machine applies only the first.
        waiting_[request.client] = request.number;
        handle(raft_.propose(encode(request)), out);
    }
}

void Node::handle(Ready ready, std::vector<Output>& out) {
    if (ready.write) {
        if (!next_) next_ = Batch{};
        next_->hard_state |= ready.hard_state_changed;
        ++next_->raft_writes;
        next_->write.merge(std::move(*ready.write));
        write_batch(out);
    }
    for (Envelope& envelope : ready.messages) {
        const uint64_t batch = batch_needed(envelope.msg);
        if (batch <= saved_) {
            out.emplace_back(std::move(envelope));
        } else {
            held_.push_back({batch, std::move(envelope)});
        }
    }
    if (ready.installed) {
        kv_ = load(raft_.snapshot().data);
        applied_ = raft_.snapshot().index;
    }
    apply_committed(out);
    for (uint64_t id : ready.reads) {
        const auto read = reads_.extract(id);
        const Request& request = read.mapped();
        out.emplace_back(
            Reply{request.client, request.number, kv_.get(request.op.key), std::nullopt});
    }
    for (uint64_t id : ready.failed_reads) {
        out.emplace_back(redirect(reads_.extract(id).mapped()));
    }
}

// The number of the last batch this message depends on.
uint64_t Node::batch_needed(const Message& msg) const {
#ifdef FAULTLINE_BUG_ACK_BEFORE_SYNC
    if (msg.type == MsgType::AppendReply || msg.type == MsgType::VoteReply) return 0;
#endif
    // A leader's term and vote were durable before it could win. Its followers may save an entry
    // before it does, because it counts itself only once its own copy is durable.
    if (msg.type == MsgType::Append || msg.type == MsgType::InstallSnapshot) return 0;
    const auto matters = [&](const std::optional<Batch>& batch) {
        if (!batch) return false;
        if (batch->hard_state) return true;
        // Accepting entries up to `index` promises that they are durable.
        const bool promises_log = msg.type == MsgType::AppendReply && msg.granted;
        return promises_log && batch->write.first != 0 &&
               (batch->write.snapshot || batch->write.first <= msg.index);
    };
    if (matters(next_)) return saved_ + 2;
    if (matters(saving_)) return saved_ + 1;
    return 0;
}

void Node::write_batch(std::vector<Output>& out) {
    if (!next_ || saving_) return;
    out.emplace_back(storage_.begin(next_->write));
    saving_ = std::exchange(next_, std::nullopt);
}

void Node::apply_committed(std::vector<Output>& out) {
    while (applied_ < raft_.commit()) {
        const Entry& entry = raft_.entry(++applied_);
        if (entry.command.empty()) continue;
        const std::optional<Request> request = decode(entry.command);
        if (!request) throw std::logic_error("committed entry cannot be decoded");
        const std::optional<Result> result = kv_.apply(*request);
        const auto it = waiting_.find(request->client);
        if (result && it != waiting_.end() && it->second == request->number) {
            out.emplace_back(Reply{request->client, request->number, result, std::nullopt});
            waiting_.erase(it);
        }
    }
}

void Node::maybe_snapshot(std::vector<Output>& out) {
    if (snapshot_every_ == 0 || applied_ < raft_.snapshot().index + snapshot_every_) return;
    handle(raft_.compact(applied_, kv_.serialize()), out);
}

Reply Node::redirect(const Request& request) const {
    return {request.client, request.number, std::nullopt, raft_.leader()};
}

}  // namespace faultline
