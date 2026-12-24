#include "node/node.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace faultline {

static HardState recover(HardState hard) {
#ifdef FAULTLINE_BUG_FORGET_VOTE
    hard.voted_for.reset();
#endif
    return hard;
}

void DurableState::apply(const DurableWrite& write) {
    hard = write.hard;
    if (write.first == 0) return;
    log.resize(static_cast<size_t>(write.first - 1));
    log.insert(log.end(), write.entries.begin(), write.entries.end());
}

Node::Node(RaftConfig cfg, DurableState durable, const Rng& rng, SimTime now)
    : raft_(std::move(cfg), recover(durable.hard), std::move(durable.log), rng, now) {}

std::vector<Output> Node::step(SimTime now, const Input& input) {
    std::vector<Output> out;
    if (std::holds_alternative<Tick>(input)) {
        timer_.reset();
        handle(raft_.tick(now), out);
    } else if (const auto* received = std::get_if<Receive>(&input)) {
        handle(raft_.receive(now, received->from, received->msg), out);
    } else if (const auto* request = std::get_if<Request>(&input)) {
        on_request(now, *request, out);
    } else if (const auto* done = std::get_if<DiskComplete>(&input)) {
        last_durable_ = std::max(last_durable_, done->op);
        while (!held_.empty() && held_.front().needs <= last_durable_) {
            out.emplace_back(std::move(held_.front().envelope));
            held_.pop_front();
        }
        handle(raft_.persisted(std::exchange(in_flight_size_, 0)), out);
        write_batch(out);
    }
    const SimTime deadline = raft_.deadline();
    if (timer_ != deadline) {
        timer_ = deadline;
        out.emplace_back(SetTimer{deadline});
    }
    return out;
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
        ++batch_size_;
        if (batch_) {
            batch_->merge(std::move(*ready.write));
        } else {
            batch_ = std::move(ready.write);
        }
        write_batch(out);
    }
    // Conservative: wait for everything issued so far, not only what this message needs.
#ifdef FAULTLINE_BUG_ACK_BEFORE_SYNC
    const DiskOpId needs = 0;
#else
    const DiskOpId needs = batch_ ? last_issued_ + 1 : last_issued_;
#endif
    for (Envelope& envelope : ready.messages) {
        if (needs <= last_durable_) {
            out.emplace_back(std::move(envelope));
        } else {
            held_.push_back({needs, std::move(envelope)});
        }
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

void Node::write_batch(std::vector<Output>& out) {
    if (!batch_ || last_issued_ != last_durable_) return;
    out.emplace_back(Persist{++last_issued_, std::move(*batch_)});
    batch_.reset();
    in_flight_size_ = std::exchange(batch_size_, 0);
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

Reply Node::redirect(const Request& request) const {
    return {request.client, request.number, std::nullopt, raft_.leader()};
}

}  // namespace faultline
