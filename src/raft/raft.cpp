#include "raft/raft.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace faultline {

Raft::Raft(RaftConfig cfg, HardState durable, const Rng& rng, SimTime now)
    : cfg_(std::move(cfg)), rng_(rng), hard_(durable) {
    assert(cfg_.members.contains(cfg_.id));
    assert(0 < cfg_.election_min && cfg_.election_min <= cfg_.election_max);
    reset_election_timer(now);
}

SimTime Raft::deadline() const {
    return role_ == Role::Leader ? std::min(heartbeat_deadline_, election_deadline_)
                                 : election_deadline_;
}

Ready Raft::tick(SimTime now) {
    const HardState before = hard_;
    if (role_ != Role::Leader) {
        if (now >= election_deadline_) start_pre_vote(now);
        return finish(before);
    }
    if (now >= election_deadline_) {
        // Without this, a leader that can send but not receive would keep the others quiet
        // forever. It affects liveness only, never safety.
        if (!is_majority(heard_)) {
            step_down(now);
            return finish(before);
        }
        heard_ = {cfg_.id};
        election_deadline_ = now + cfg_.election_max;
    }
    if (now >= heartbeat_deadline_) send_heartbeats(now);
    return finish(before);
}

Ready Raft::receive(SimTime now, NodeId from, const Message& msg) {
    const HardState before = hard_;
    if (from != cfg_.id && cfg_.members.contains(from)) on_message(now, from, msg);
    return finish(before);
}

void Raft::on_message(SimTime now, NodeId from, const Message& msg) {
    switch (msg.type) {
        case MsgType::PreVote: {
            const bool leader_is_alive =
                role_ == Role::Leader ||
                (last_leader_contact_ && now < *last_leader_contact_ + cfg_.election_min);
            const bool granted = msg.term > hard_.term && !leader_is_alive;
            out_.push_back(
                {from, {MsgType::PreVoteReply, granted ? msg.term : hard_.term, granted}});
            break;
        }
        case MsgType::PreVoteReply:
            if (!msg.granted) {
                observe_term(now, msg.term);
            } else if (role_ == Role::PreCandidate && msg.term == hard_.term + 1) {
                votes_.insert(from);
                if (is_majority(votes_)) start_election(now);
            }
            break;
        case MsgType::Vote: {
            observe_term(now, msg.term);
            const bool granted = msg.term == hard_.term && hard_.voted_for.value_or(from) == from;
            if (granted) {
                hard_.voted_for = from;
                reset_election_timer(now);
            }
            out_.push_back({from, {MsgType::VoteReply, hard_.term, granted}});
            break;
        }
        case MsgType::VoteReply:
            observe_term(now, msg.term);
            if (msg.granted && role_ == Role::Candidate && msg.term == hard_.term) {
                votes_.insert(from);
                if (is_majority(votes_)) become_leader(now);
            }
            break;
        case MsgType::Heartbeat:
            observe_term(now, msg.term);
            if (msg.term == hard_.term && role_ != Role::Leader) {
                role_ = Role::Follower;
                leader_ = from;
                last_leader_contact_ = now;
                reset_election_timer(now);
            }
            // A stale leader learns about the newer term from this reply.
            out_.push_back({from, {MsgType::HeartbeatReply, hard_.term}});
            break;
        case MsgType::HeartbeatReply:
            observe_term(now, msg.term);
            if (role_ == Role::Leader && msg.term == hard_.term) heard_.insert(from);
            break;
    }
}

// Any message from a newer term makes this node a follower in that term.
void Raft::observe_term(SimTime now, Term term) {
    if (term <= hard_.term) return;
    hard_ = {term, std::nullopt};
    step_down(now);
}

void Raft::step_down(SimTime now) {
    // A leader's deadline is its quorum check, so it needs a real election timer. Everyone else
    // keeps theirs: seeing a new term is not a reason to wait longer.
    if (role_ == Role::Leader) reset_election_timer(now);
    role_ = Role::Follower;
    leader_.reset();
    votes_.clear();
    heard_.clear();
}

void Raft::start_pre_vote(SimTime now) {
    role_ = Role::PreCandidate;
    leader_.reset();
    votes_ = {cfg_.id};
    reset_election_timer(now);
    broadcast({MsgType::PreVote, hard_.term + 1});
}

void Raft::start_election(SimTime now) {
    role_ = Role::Candidate;
    hard_ = {hard_.term + 1, cfg_.id};
    votes_ = {cfg_.id};
    reset_election_timer(now);
    broadcast({MsgType::Vote, hard_.term});
}

void Raft::become_leader(SimTime now) {
    role_ = Role::Leader;
    leader_ = cfg_.id;
    votes_.clear();
    heard_ = {cfg_.id};
    election_deadline_ = now + cfg_.election_max;
    send_heartbeats(now);
}

void Raft::send_heartbeats(SimTime now) {
    heartbeat_deadline_ = now + cfg_.heartbeat;
    broadcast({MsgType::Heartbeat, hard_.term});
}

void Raft::reset_election_timer(SimTime now) {
    election_deadline_ = now + rng_.range(cfg_.election_min, cfg_.election_max);
}

bool Raft::is_majority(const std::set<NodeId>& nodes) const {
    return nodes.size() * 2 > cfg_.members.size();
}

void Raft::broadcast(const Message& msg) {
    for (NodeId to : cfg_.members) {
        if (to != cfg_.id) out_.push_back({to, msg});
    }
}

Ready Raft::finish(const HardState& before) {
    Ready ready;
    if (hard_ != before) ready.persist = hard_;
    ready.messages = std::exchange(out_, {});
    return ready;
}

}  // namespace faultline
