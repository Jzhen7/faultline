#include "sim/sim.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace faultline {

namespace {

constexpr uint64_t kMillion = 1'000'000;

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
        case MsgType::Heartbeat:
            return "Heartbeat";
        case MsgType::HeartbeatReply:
            return "HeartbeatReply";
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
    for (size_t i = 0; i < spec_.script.size(); ++i) schedule_fault(i);
    queue_.emplace(std::pair{spec_.config.duration, kHealSeq}, Event{});
    for (NodeId id = 0; id < spec_.config.nodes; ++id) start(id);
}

bool Simulation::step() {
    if (done_) return false;
    // Every running node always has a timer, and healing restarts every node.
    assert(!queue_.empty());
    const auto item = queue_.extract(queue_.begin());
    const Event& event = item.mapped();
    if (healed_ && item.key().first > spec_.config.duration + spec_.config.liveness_limit) {
        now_ = spec_.config.duration + spec_.config.liveness_limit;
        fail({ViolationKind::NoLeader, "all nodes healthy, but no agreed leader within the limit"});
    } else {
        now_ = item.key().first;
        ++result_.stats.events;
        dispatch(event);
        record(item.key().second, event);
        const Machine& m = machines_[event.node];
        if (m.node) {
            const Raft& raft = m.node->raft();
            if (auto broken = invariants_.observe(event.node, raft.role(), raft.term())) {
                fail(std::move(*broken));
            }
        }
        if (healed_ && settled()) done_ = true;
    }
    result_.hash = hash_.value();
    result_.stats.elections = invariants_.terms_with_leader();
    result_.stats.sim_time = now_;
    return !done_;
}

void Simulation::dispatch(const Event& event) {
    Machine& m = machines_[event.node];
    switch (event.kind) {
        case EventKind::Deliver:
            if (m.node) drive(event.node, Receive{event.from, event.msg});
            break;
        case EventKind::Timer:
            if (m.node && event.life == m.life && event.tag == m.timer) drive(event.node, Tick{});
            break;
        case EventKind::DiskDone:
            if (m.node && event.life == m.life) {
                assert(!m.writes.empty() && m.writes.front().op == event.tag);
                m.durable = m.writes.front().state;
                m.writes.pop_front();
                invariants_.persisted(event.node, m.durable.term);
                drive(event.node, DiskComplete{event.tag});
            }
            break;
        case EventKind::FaultInjected:
            if (event.fault == FaultKind::Crash) {
                crash(event.node);
            } else if (!m.node) {
                start(event.node);
            }
            break;
        case EventKind::Heal:
            healed_ = true;
            for (NodeId id = 0; id < spec_.config.nodes; ++id) {
                if (!machines_[id].node) start(id);
            }
            break;
    }
}

Node& Simulation::running(NodeId id) {
    std::optional<Node>& node = machines_[id].node;
    if (!node) throw std::logic_error("input delivered to a node that is down");
    return *node;
}

void Simulation::drive(NodeId id, const Input& input) {
    Machine& m = machines_[id];
    for (const Output& output : running(id).step(local_time(m), input)) {
        if (const auto* envelope = std::get_if<Envelope>(&output)) {
            transmit(id, *envelope);
        } else if (const auto* write = std::get_if<Persist>(&output)) {
            m.writes.push_back(*write);
            const uint64_t took = disk_rng_.range(spec_.config.disk_min, spec_.config.disk_max);
            m.disk_free_at = std::max(m.disk_free_at, now_) + took;
            Event e;
            e.kind = EventKind::DiskDone;
            e.node = id;
            e.tag = write->op;
            e.life = m.life;
            schedule(m.disk_free_at, e);
        } else if (const auto* timer = std::get_if<SetTimer>(&output)) {
            set_timer(id, timer->at);
        }
    }
}

void Simulation::transmit(NodeId from, const Envelope& envelope) {
    int copies = 1;
    if (!healed_) {
        if (network_rng_.chance(spec_.config.loss_ppm)) return;
        if (network_rng_.chance(spec_.config.duplicate_ppm)) copies = 2;
    }
    Event e;
    e.kind = EventKind::Deliver;
    e.node = envelope.to;
    e.from = from;
    e.msg = envelope.msg;
    e.sent = now_;
    for (int i = 0; i < copies; ++i) {
        // Independent delays are what reorder messages.
        const SimTime delay =
            network_rng_.range(spec_.config.latency_min, spec_.config.latency_max);
        schedule(now_ + delay, e);
    }
}

void Simulation::crash(NodeId id) {
    Machine& m = machines_[id];
    if (!m.node) return;
    m.node.reset();
    ++result_.stats.crashes;
    // Any number of the unconfirmed writes, oldest first, may have reached the disk.
    const uint64_t kept = disk_rng_.range(0, m.writes.size());
    if (kept > 0) m.durable = m.writes[static_cast<size_t>(kept - 1)].state;
    m.writes.clear();
    invariants_.crashed(id);
}

void Simulation::start(NodeId id) {
    Machine& m = machines_[id];
    ++m.life;
    m.disk_free_at = now_;
    RaftConfig cfg;
    cfg.id = id;
    for (NodeId n = 0; n < spec_.config.nodes; ++n) cfg.members.insert(n);
    cfg.heartbeat = spec_.config.heartbeat;
    cfg.election_min = spec_.config.election_min;
    cfg.election_max = spec_.config.election_max;
    m.node.emplace(cfg, m.durable, Rng::stream(spec_.seed, {5, id, m.life}), local_time(m));
    set_timer(id, m.node->raft().deadline());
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
    schedule(std::max(at, now_), e);
}

SimTime Simulation::local_time(const Machine& m) const {
    return m.clock_start + now_ * m.clock_rate / kMillion;
}

// Every node is up and follows the same leader in the same term.
bool Simulation::settled() const {
    std::optional<NodeId> leader;
    std::optional<Term> term;
    bool leader_agrees = false;
    for (const Machine& m : machines_) {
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

void Simulation::schedule(uint64_t at, const Event& event) {
    queue_.emplace(std::pair{at, next_seq_++}, event);
}

void Simulation::schedule_fault(size_t index) {
    const Fault& f = spec_.script[index];
    Event e;
    e.kind = EventKind::FaultInjected;
    e.node = f.node;
    e.fault = f.kind;
    queue_.emplace(std::pair{f.at, uint64_t{index}}, e);
}

void Simulation::advance_to(uint64_t time) {
    while (!done_ && queue_.begin()->first.first <= time) step();
    if (!done_) now_ = std::max(now_, time);
}

bool Simulation::inject(FaultKind kind, NodeId node) {
    if (done_ || healed_) return false;
    spec_.script.push_back({now_ + 1, kind, node});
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
            found.push_back({e.from, e.node, e.msg, e.sent, key.first});
        }
    }
    return found;
}

const Raft* Simulation::raft(NodeId id) const {
    const std::optional<Node>& node = machines_.at(id).node;
    return node ? &node->raft() : nullptr;
}

void Simulation::fail(Violation violation) {
    result_.violation = std::move(violation);
    result_.failed_at = now_;
    done_ = true;
}

void Simulation::record(uint64_t seq, const Event& event) {
    hash_.add(now_);
    hash_.add(seq);
    hash_.add(static_cast<uint8_t>(event.kind));
    hash_.add(event.node);
    hash_.add(event.from);
    hash_.add(static_cast<uint8_t>(event.msg.type));
    hash_.add(event.msg.term);
    hash_.add(static_cast<uint8_t>(event.msg.granted));
    hash_.add(event.tag);
    hash_.add(event.life);
    hash_.add(static_cast<uint8_t>(event.fault));
    const Machine& m = machines_[event.node];
    hash_.add(static_cast<uint8_t>(m.node.has_value()));
    if (m.node) {
        hash_.add(static_cast<uint8_t>(m.node->raft().role()));
        hash_.add(m.node->raft().term());
    }
    if (!keep_trace_) return;

    std::string line = std::to_string(now_) + "us #" + std::to_string(seq) + " ";
    const std::string node = "node " + std::to_string(event.node);
    switch (event.kind) {
        case EventKind::Deliver:
            line += node + " <- " + std::to_string(event.from) + " " + name(event.msg.type) +
                    " term " + std::to_string(event.msg.term);
            if (event.msg.type == MsgType::PreVoteReply || event.msg.type == MsgType::VoteReply) {
                line += event.msg.granted ? " granted" : " refused";
            }
            break;
        case EventKind::Timer:
            line += node + " timer";
            break;
        case EventKind::DiskDone:
            line += node + " disk write " + std::to_string(event.tag) + " done";
            break;
        case EventKind::FaultInjected:
            line += std::string("FAULT ") + faultline::name(event.fault) + " " + node;
            break;
        case EventKind::Heal:
            line += "HEAL everything";
            break;
    }
    if (event.kind != EventKind::Heal) {
        line += m.node ? std::string(" => ") + name(m.node->raft().role()) + ", term " +
                             std::to_string(m.node->raft().term())
                       : " => down";
    }
    result_.trace.push_back(std::move(line));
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
    return std::to_string(seed) + " " + std::to_string(nodes) + " " + hex;
}

}  // namespace faultline
