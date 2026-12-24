#include "sim/sim.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace faultline {

namespace {

constexpr uint64_t kMillion = 1'000'000;
constexpr uint64_t kCheckerBudget = 2'000'000;

const char* name(MsgType type) {
    switch (type) {
        case MsgType::PreVote:
            return "PreVote";
        case MsgType::PreVoteReply:
            return "PreVoteReply";
        case MsgType::Vote:
            return "Vote";
        case MsgType::VoteReply:
            return "VoteReply";
        case MsgType::Append:
            return "Append";
        case MsgType::AppendReply:
            return "AppendReply";
        case MsgType::InstallSnapshot:
            return "InstallSnapshot";
    }
    return "?";
}

const char* name(Role role) {
    switch (role) {
        case Role::Follower:
            return "follower";
        case Role::PreCandidate:
            return "pre-candidate";
        case Role::Candidate:
            return "candidate";
        case Role::Leader:
            return "leader";
    }
    return "?";
}

std::string text(uint64_t v) { return std::to_string(v); }

std::string text(const Request& r) {
    std::string out = "client " + text(r.client) + " #" + text(r.number) + " ";
    switch (r.op.type) {
        case OpType::Get:
            return out + "get " + r.op.key;
        case OpType::Put:
            return out + "put " + r.op.key + "=" + r.op.value;
        case OpType::Delete:
            return out + "delete " + r.op.key;
        case OpType::CompareAndSwap:
            return out + "swap " + r.op.key + " from " + r.op.expected.value_or("(absent)") +
                   " to " + r.op.value;
    }
    return out;
}

void add(TraceHash& hash, const Message& m) {
    hash.add(static_cast<uint8_t>(m.type));
    hash.add(m.term);
    hash.add(static_cast<uint8_t>(m.granted));
    hash.add(m.index);
    hash.add(m.log_term);
    hash.add(uint64_t{m.entries.size()});
    for (const Entry& e : m.entries) {
        hash.add(e.term);
        hash.add(e.command);
    }
    hash.add(m.commit);
    hash.add(m.data);
    hash.add(m.read_round);
    hash.add(m.conflict_term);
    hash.add(m.conflict_index);
}

}  // namespace

Simulation::Simulation(RunSpec spec, bool keep_trace)
    : spec_(std::move(spec)),
      keep_trace_(keep_trace),
      machines_(spec_.config.nodes),
      network_rng_(Rng::stream(spec_.seed, {2})),
      disk_rng_(Rng::stream(spec_.seed, {3})) {
    assert(validate(spec_).empty());
    Rng clock_rng = Rng::stream(spec_.seed, {4});
    for (Machine& m : machines_) {
        m.clock_start = clock_rng.range(0, kMillion);
        m.clock_rate =
            clock_rng.range(kMillion - spec_.config.drift_ppm, kMillion + spec_.config.drift_ppm);
    }
    for (Machine& m : machines_) m.disk.apply(format_disk());
    for (size_t i = 0; i < spec_.script.size(); ++i) schedule_fault(i);
    queue_.emplace(std::pair{spec_.config.duration, kHealSeq}, Event{});
    for (NodeId id = 0; id < spec_.config.nodes; ++id) start(id);
    for (uint32_t id = 0; id < spec_.config.clients; ++id) {
        clients_.push_back({Rng::stream(spec_.seed, {6, id}), {}, {}, 0, false, 0, 0, {}});
        clients_.back().request.client = id;
        client_sleep(id, clients_.back().rng.range(0, spec_.config.think_max));
    }
}

bool Simulation::step() {
    if (done_) return false;
    // Every running node always has a timer, and healing restarts every node.
    assert(!queue_.empty());
    const uint64_t limit = spec_.config.duration + spec_.config.liveness_limit;
    if (healed_ && queue_.begin()->first.first > limit) {
        now_ = limit;
        check(Violation{ViolationKind::NoProgress,
                        "everything healed, but no agreed leader and new write within the limit"});
    } else {
        const auto item = queue_.extract(queue_.begin());
        const Event& event = item.mapped();
        now_ = item.key().first;
        ++result_.stats.events;
        dispatch(event);
        record(item.key().first, item.key().second, event);
        if (const Raft* r = raft(event.node)) check(invariants_.observe(*r));
        if (!done_ && healed_ && settled()) finish();
    }
    result_.hash = hash_.value();
    result_.stats.elections = invariants_.terms_with_leader();
    result_.stats.sim_time = now_;
    return !done_;
}

void Simulation::dispatch(const Event& event) {
    Machine& m = machines_[event.node];
    const bool at_node = event.kind == EventKind::Deliver || event.kind == EventKind::Timer ||
                         event.kind == EventKind::DiskDone ||
                         event.kind == EventKind::ClientRequest;
    if (at_node && !m.node) return;
    if (at_node && m.paused) {
        m.backlog.push_back(event);
        return;
    }
    switch (event.kind) {
        case EventKind::Deliver:
            if (!cut_.contains({event.from, event.node})) {
                drive(event.node, Receive{event.from, event.msg});
            }
            break;
        case EventKind::Timer:
            if (event.life == m.life && event.tag == m.timer) drive(event.node, Tick{});
            break;
        case EventKind::DiskDone:
            if (event.life == m.life && m.writing) {
                m.disk.apply(*m.writing);
                m.writing.reset();
                drive(event.node, DiskComplete{});
                invariants_.persisted(event.node, running(event.node).durable_term());
            }
            break;
        case EventKind::ClientRequest:
            drive(event.node, event.request);
            break;
        case EventKind::ClientReply:
            client_reply(event.client, event.reply);
            break;
        case EventKind::ClientWake:
            if (event.tag == clients_[event.client].timer) client_wake(event.client);
            break;
        case EventKind::FaultInjected:
            dispatch_fault(event);
            break;
        case EventKind::Heal:
            heal();
            break;
    }
}

void Simulation::dispatch_fault(const Event& event) {
    Machine& m = machines_[event.node];
    switch (event.fault) {
        case FaultKind::Crash:
            crash(event.node);
            break;
        case FaultKind::Restart:
            if (!m.node) start(event.node);
            break;
        case FaultKind::Pause:
            if (m.node) m.paused = true;
            break;
        case FaultKind::Resume:
            resume(event.node);
            break;
        case FaultKind::Cut:
            cut_.insert({event.node, event.from});
            break;
        case FaultKind::Join:
            cut_.erase({event.node, event.from});
            break;
        case FaultKind::Corrupt: {
            // Its own stream, so that removing other faults does not change the damage.
            Rng rng = Rng::stream(spec_.seed, {7, event.node, now_});
            m.disk.corrupt(rng);
            break;
        }
        case FaultKind::Wipe:
            m.disk.wipe();
            break;
    }
}

void Simulation::heal() {
    healed_ = true;
    healed_history_ = history_.size();
    cut_.clear();
    for (NodeId id = 0; id < spec_.config.nodes; ++id) {
        resume(id);
        if (!machines_[id].node) start(id);
    }
}

Node& Simulation::running(NodeId id) {
    std::optional<Node>& node = machines_[id].node;
    if (!node) throw std::logic_error("input delivered to a node that is down");
    return *node;
}

void Simulation::drive(NodeId id, const Input& input) {
    Machine& m = machines_[id];
    Node& node = running(id);
    std::vector<Output> outputs = node.step(local_time(m), input);
    check_log(id);
    carry_out(id, std::move(outputs));
}

// Tells the checker what the last step did to the node's log.
void Simulation::check_log(NodeId id) {
    Node& node = running(id);
    const Raft& raft = node.raft();
    const Snapshot& snapshot = raft.snapshot();
    const LogChange change = node.take_log_change();
    if (change.installed) check(invariants_.log_starts_after(id, snapshot.index, snapshot.term));
    if (change.first != 0) {
        std::vector<Entry> entries;
        for (Index i = change.first; i <= raft.last_index(); ++i) entries.push_back(raft.entry(i));
        check(invariants_.log_changed(id, change.first, entries));
    }
    Index& seen = machines_[id].snapshot_seen;
    if (snapshot.index > seen) {
        seen = snapshot.index;
        ++result_.stats.snapshots;
        check(invariants_.snapshot(id, snapshot));
    }
}

void Simulation::carry_out(NodeId id, std::vector<Output> outputs) {
    Machine& m = machines_[id];
    for (Output& output : outputs) {
        Event e;
        if (auto* envelope = std::get_if<Envelope>(&output)) {
            if (cut_.contains({id, envelope->to})) continue;
            e.kind = EventKind::Deliver;
            e.node = envelope->to;
            e.from = id;
            e.msg = std::move(envelope->msg);
            e.sent = now_;
            transmit(e);
        } else if (auto* op = std::get_if<DiskOp>(&output)) {
            assert(!m.writing);
            m.writing = std::move(*op);
            e.kind = EventKind::DiskDone;
            e.node = id;
            e.life = m.life;
            schedule(now_ + disk_rng_.range(spec_.config.disk_min, spec_.config.disk_max),
                     std::move(e));
        } else if (auto* reply = std::get_if<Reply>(&output)) {
            e.kind = EventKind::ClientReply;
            e.node = id;
            e.client = static_cast<uint32_t>(reply->client);
            e.reply = std::move(*reply);
            transmit(e);
        } else if (const auto* timer = std::get_if<SetTimer>(&output)) {
            set_timer(id, timer->at);
        }
    }
}

void Simulation::transmit(const Event& event) {
    int copies = 1;
    if (!healed_) {
        if (network_rng_.chance(spec_.config.loss_ppm)) return;
        if (network_rng_.chance(spec_.config.duplicate_ppm)) copies = 2;
    }
    for (int i = 0; i < copies; ++i) {
        // Independent delays are what reorder messages.
        const uint64_t delay =
            network_rng_.range(spec_.config.latency_min, spec_.config.latency_max);
        schedule(now_ + delay, event);
    }
}

void Simulation::crash(NodeId id) {
    Machine& m = machines_[id];
    if (!m.node) return;
    m.node.reset();
    m.paused = false;
    m.backlog.clear();
    ++result_.stats.crashes;
    // Whatever was being written may have arrived fully, partly or not at all.
    if (m.writing) m.disk.apply_torn(*m.writing, disk_rng_);
    m.writing.reset();
    invariants_.crashed(id);
}

void Simulation::start(NodeId id) {
    Machine& m = machines_[id];
    if (m.quarantined) return;
    ++m.life;
    Recovered recovered = recover(m.disk);
    if (!recovered.damage.empty()) {
        m.quarantined = true;
        ++result_.stats.quarantined;
        return;
    }
    NodeConfig cfg;
    cfg.raft.id = id;
    for (NodeId n = 0; n < spec_.config.nodes; ++n) cfg.raft.members.insert(n);
    cfg.raft.heartbeat = spec_.config.heartbeat;
    cfg.raft.election_min = spec_.config.election_min;
    cfg.raft.election_max = spec_.config.election_max;
    cfg.raft.max_batch = spec_.config.max_batch;
    cfg.snapshot_every = spec_.config.snapshot_every;
    check(invariants_.log_starts_after(id, recovered.snapshot.index, recovered.snapshot.term));
    check(invariants_.log_changed(id, recovered.snapshot.index + 1, recovered.log));
    m.snapshot_seen = 0;
    m.node.emplace(std::move(cfg), std::move(recovered), Rng::stream(spec_.seed, {5, id, m.life}),
                   local_time(m));
    carry_out(id, m.node->start());
}

void Simulation::resume(NodeId id) {
    Machine& m = machines_[id];
    m.paused = false;
    for (Event& event : std::exchange(m.backlog, {})) schedule(now_, std::move(event));
}

void Simulation::set_timer(NodeId id, SimTime local) {
    Machine& m = machines_[id];
    // Round up, so that the local clock has reached `local` when the timer fires.
    const uint64_t elapsed = local > m.clock_start ? local - m.clock_start : 0;
    const uint64_t at = (elapsed * kMillion + m.clock_rate - 1) / m.clock_rate;
    Event e;
    e.kind = EventKind::Timer;
    e.node = id;
    e.tag = ++m.timer;
    e.life = m.life;
    schedule(std::max(at, now_), std::move(e));
}

SimTime Simulation::local_time(const Machine& m) const {
    return m.clock_start + now_ * m.clock_rate / kMillion;
}

void Simulation::client_wake(uint32_t id) {
    Client& c = clients_[id];
    if (!c.operation) {
        client_start(id);
    } else if (now_ >= c.give_up_at) {
        ++result_.stats.unknown;
        client_finish(id);
    } else {  // No answer yet. Repeat the same request, perhaps elsewhere.
        if (!c.redirected) {
            c.target = static_cast<NodeId>(c.rng.range(0, spec_.config.nodes - 1));
        }
        client_send(id);
    }
}

void Simulation::client_start(uint32_t id) {
    Client& c = clients_[id];
    ++c.request.number;
    Op& op = c.request.op;
    op = {};
    op.key = "k" + text(c.rng.range(0, spec_.config.keys - 1));
    const std::string unique = text(id) + "." + text(c.request.number);
    const uint64_t what = c.rng.range(0, 99);
    if (what < 40) {
        op.type = OpType::Get;
        op.value = "";
    } else if (what < 70) {
        op.type = OpType::Put;
        op.value = unique;
    } else if (what < 80) {
        op.type = OpType::Delete;
    } else {
        op.type = OpType::CompareAndSwap;
        op.value = unique;
        op.expected = c.last_seen[op.key];
    }
    c.operation = history_.size();
    c.give_up_at = now_ + spec_.config.give_up_after;
    history_.push_back({id, op, ++next_moment_, std::nullopt, {}});
    client_send(id);
}

void Simulation::client_send(uint32_t id) {
    Client& c = clients_[id];
    c.redirected = false;
    Event e;
    e.kind = EventKind::ClientRequest;
    e.node = c.target;
    e.request = c.request;
    transmit(e);
    client_sleep(id, spec_.config.retry_after);
}

void Simulation::client_reply(uint32_t id, const Reply& reply) {
    Client& c = clients_[id];
    if (!c.operation || reply.number != c.request.number) return;  // Late or repeated.
    if (!reply.result) {
        if (c.redirected) return;  // A duplicate must not turn into another request.
        c.target =
            reply.leader.value_or(static_cast<NodeId>(c.rng.range(0, spec_.config.nodes - 1)));
        // Not at once, or clients would spin while there is no leader.
        c.redirected = true;
        client_sleep(id, c.rng.range(1'000, 20'000));
        return;
    }
    Operation& op = history_[*c.operation];
    op.finished = ++next_moment_;
    op.result = *reply.result;
    ++result_.stats.operations;
    if (op.op.type == OpType::Get) c.last_seen[op.op.key] = reply.result->value;
    if (healed_ && *c.operation >= healed_history_ && op.op.type != OpType::Get) {
        wrote_after_healing_ = true;
    }
    client_finish(id);
}

void Simulation::client_finish(uint32_t id) {
    Client& c = clients_[id];
    c.operation.reset();
    client_sleep(id, c.rng.range(0, spec_.config.think_max));
}

void Simulation::client_sleep(uint32_t id, uint64_t delay) {
    Event e;
    e.kind = EventKind::ClientWake;
    e.client = id;
    e.tag = ++clients_[id].timer;
    schedule(now_ + delay, std::move(e));
}

// Every node that is not quarantined is up and follows the same leader in the same term, and a new
// write got through.
bool Simulation::settled() const {
    if (!clients_.empty() && !wrote_after_healing_) return false;
    std::optional<NodeId> leader;
    std::optional<Term> term;
    bool leader_agrees = false;
    for (const Machine& m : machines_) {
        if (m.quarantined) continue;
        if (!m.node) return false;
        const Raft& raft = m.node->raft();
        const std::optional<NodeId> follows = raft.leader();
        if (!follows || leader.value_or(*follows) != *follows) return false;
        if (term.value_or(raft.term()) != raft.term()) return false;
        leader = follows;
        term = raft.term();
        leader_agrees |= raft.role() == Role::Leader && raft.id() == *follows;
    }
    return leader_agrees;
}

void Simulation::finish() {
    done_ = true;
    const LinearizabilityResult history = check_linearizable(history_, kCheckerBudget);
    result_.inconclusive = history.verdict == Verdict::Inconclusive;
    if (history.verdict == Verdict::NotLinearizable) {
        check(Violation{ViolationKind::NotLinearizable,
                        "no order of operations on key " + history.key + " explains the answers"});
    }
}

void Simulation::schedule(uint64_t at, Event event) {
    queue_.emplace(std::pair{at, next_seq_++}, std::move(event));
}

void Simulation::schedule_fault(size_t index) {
    const Fault& f = spec_.script[index];
    Event e;
    e.kind = EventKind::FaultInjected;
    e.node = f.node;
    e.from = f.peer;
    e.fault = f.kind;
    queue_.emplace(std::pair{f.at, uint64_t{index}}, std::move(e));
}

void Simulation::advance_to(uint64_t time) {
    while (!done_ && queue_.begin()->first.first <= time) step();
    if (!done_) now_ = std::max(now_, time);
}

bool Simulation::inject(Fault fault) {
    if (done_ || healed_) return false;
    fault.at = now_ + 1;
    spec_.script.push_back(fault);
    if (!validate(spec_).empty()) {
        spec_.script.pop_back();
        return false;
    }
    schedule_fault(spec_.script.size() - 1);
    return true;
}

std::vector<Simulation::InFlight> Simulation::in_flight() const {
    std::vector<InFlight> found;
    for (const auto& [key, e] : queue_) {
        if (e.kind == EventKind::Deliver) {
            found.push_back({e.from, e.node, &e.msg, e.sent, key.first});
        }
    }
    return found;
}

const Raft* Simulation::raft(NodeId id) const {
    const std::optional<Node>& node = machines_.at(id).node;
    return node ? &node->raft() : nullptr;
}

// Keeps the first violation and ends the run.
void Simulation::check(const std::optional<Violation>& violation) {
    if (!violation || result_.violation) return;
    result_.violation = violation;
    result_.failed_at = now_;
    done_ = true;
}

void Simulation::record(uint64_t at, uint64_t seq, const Event& event) {
    hash_.add(at);
    hash_.add(seq);
    hash_.add(static_cast<uint8_t>(event.kind));
    hash_.add(event.node);
    hash_.add(event.from);
    hash_.add(event.tag);
    hash_.add(event.life);
    hash_.add(event.client);
    hash_.add(static_cast<uint8_t>(event.fault));
    if (event.kind == EventKind::Deliver) add(hash_, event.msg);
    if (event.kind == EventKind::ClientRequest) hash_.add(encode(event.request));
    if (event.kind == EventKind::ClientReply) {
        const std::optional<Result>& result = event.reply.result;
        hash_.add(event.reply.number);
        hash_.add(static_cast<uint8_t>(result ? (result->ok ? 2 : 1) : 0));
        hash_.add(result && result->value ? *result->value : std::string("-"));
    }
    if (const Raft* r = raft(event.node)) {
        hash_.add(static_cast<uint8_t>(r->role()));
        hash_.add(r->term());
        hash_.add(r->commit());
        hash_.add(r->last_index());
    }
    if (keep_trace_) {
        result_.trace.push_back(text(at) + "us #" + text(seq) + " " + describe(event));
    }
}

std::string Simulation::describe(const Event& event) const {
    const std::string node = "node " + text(event.node);
    std::string line;
    switch (event.kind) {
        case EventKind::Deliver: {
            const Message& m = event.msg;
            line = node + " <- " + text(event.from) + " " + name(m.type) + " term " + text(m.term) +
                   " index " + text(m.index);
            if (m.type == MsgType::Append) {
                line += " +" + text(m.entries.size()) + " entries, commit " + text(m.commit);
            } else if (m.type != MsgType::PreVote && m.type != MsgType::Vote) {
                line += m.granted ? " yes" : " no";
            }
            if (cut_.contains({event.from, event.node})) line += " (lost: link is cut)";
            break;
        }
        case EventKind::Timer:
            line = node + " timer";
            break;
        case EventKind::DiskDone:
            line = node + " disk write done";
            break;
        case EventKind::ClientRequest:
            line = node + " <- " + text(event.request);
            break;
        case EventKind::ClientReply: {
            const std::optional<Result>& r = event.reply.result;
            line = "client " + text(event.client) + " #" + text(event.reply.number) + " <- " + node;
            if (!r) return line + " not the leader";
            return line + (r->ok ? " ok " : " failed ") + r->value.value_or("");
        }
        case EventKind::ClientWake:
            return "client " + text(event.client) + " timer";
        case EventKind::FaultInjected:
            line = std::string("FAULT ") + faultline::name(event.fault) + " " + node;
            if (has_peer(event.fault)) line += " -> " + text(event.from);
            break;
        case EventKind::Heal:
            return "HEAL everything";
    }
    const Raft* r = raft(event.node);
    if (r == nullptr) return line + (quarantined(event.node) ? " => QUARANTINED" : " => down");
    return line + " => " + name(r->role()) + ", term " + text(r->term()) + ", log " +
           text(r->last_index()) + ", commit " + text(r->commit()) +
           (machines_[event.node].paused ? ", paused" : "");
}

RunResult run(const RunSpec& spec, bool keep_trace) {
    Simulation sim(spec, keep_trace);
    while (sim.step()) {
    }
    return sim.result();
}

std::string hash_line(uint64_t seed) {
    const uint32_t nodes = seed % 2 == 0 ? 3 : 5;
    const uint64_t hash = run(random_run(seed, nodes, 10'000'000)).hash;
    std::string hex;
    for (int shift = 60; shift >= 0; shift -= 4) hex += "0123456789abcdef"[(hash >> shift) & 15];
    return text(seed) + " " + text(nodes) + " " + hex;
}

}  // namespace faultline
