#pragma once
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

#include "raft/rng.h"

// Raft consensus as a pure state machine: no I/O, clock or threads.
//
// Milestone 1 covers leader election: PreVote, voting, heartbeats, and a leader that steps down
// when it can no longer hear a majority. Log replication arrives in milestone 3.
namespace faultline {

using SimTime = uint64_t;  // Microseconds. Raft only ever sees its own node's local clock.
using Term = uint64_t;
using NodeId = uint32_t;

// Must be durable before any message that depends on it is sent.
struct HardState {
    Term term = 0;
    std::optional<NodeId> voted_for;
    bool operator==(const HardState&) const = default;
};

enum class MsgType : uint8_t {
    PreVote,       // "Would you vote for me in `term`?" Changes no state on either side.
    PreVoteReply,  // Granted: `term` echoes the proposal. Refused: the replier's own term.
    Vote,
    VoteReply,
    Heartbeat,
    HeartbeatReply,
};

struct Message {
    MsgType type = MsgType::PreVote;
    Term term = 0;
    bool granted = false;  // Vote and pre-vote replies only.
    bool operator==(const Message&) const = default;
};

struct Envelope {
    NodeId to = 0;
    Message msg;
    bool operator==(const Envelope&) const = default;
};

enum class Role : uint8_t { Follower, PreCandidate, Candidate, Leader };

struct Ready {
    std::optional<HardState> persist;  // Must be durable before `messages` are sent.
    std::vector<Envelope> messages;
};

struct RaftConfig {
    NodeId id = 0;
    std::set<NodeId> members;  // Every member of the cluster, including `id`.
    SimTime heartbeat = 50'000;
    SimTime election_min = 150'000;
    SimTime election_max = 300'000;
};

class Raft {
  public:
    // Starts, or restarts, from whatever was durable.
    Raft(RaftConfig cfg, HardState durable, const Rng& rng, SimTime now);

    Ready tick(SimTime now);
    Ready receive(SimTime now, NodeId from, const Message& msg);

    // The local time at which the next tick is needed.
    SimTime deadline() const;

    NodeId id() const { return cfg_.id; }
    Role role() const { return role_; }
    Term term() const { return hard_.term; }
    std::optional<NodeId> leader() const { return leader_; }

  private:
    void on_message(SimTime now, NodeId from, const Message& msg);
    void observe_term(SimTime now, Term term);
    void step_down(SimTime now);
    void start_pre_vote(SimTime now);
    void start_election(SimTime now);
    void become_leader(SimTime now);
    void send_heartbeats(SimTime now);
    void reset_election_timer(SimTime now);
    bool is_majority(const std::set<NodeId>& nodes) const;
    void broadcast(const Message& msg);
    Ready finish(const HardState& before);

    RaftConfig cfg_;
    Rng rng_;
    HardState hard_;
    Role role_ = Role::Follower;
    std::optional<NodeId> leader_;
    std::set<NodeId> votes_;  // Grants in the current pre-vote or vote round, including our own.
    std::set<NodeId> heard_;  // Leader only: who has answered since the last quorum check.
    SimTime election_deadline_ = 0;
    SimTime heartbeat_deadline_ = 0;
    std::optional<SimTime> last_leader_contact_;
    std::vector<Envelope> out_;
};

}  // namespace faultline
