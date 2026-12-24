#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "raft/rng.h"

// Raft consensus as a pure state machine: no I/O, clock or threads.
//
// Elections use PreVote, and a leader steps down when it can no longer hear a majority. Reads use
// ReadIndex. A leader sends its snapshot to followers that need entries it no longer has.
namespace faultline {

using SimTime = uint64_t;  // Microseconds. Raft only ever sees its own node's local clock.
using Term = uint64_t;
using Index = uint64_t;  // Log positions start at 1; 0 means "before the first entry".
using NodeId = uint32_t;

// Must be durable before any message that depends on it is sent.
struct HardState {
    Term term = 0;
    std::optional<NodeId> voted_for;
    bool operator==(const HardState&) const = default;
};

struct Entry {
    Term term = 0;
    std::string command;  // Opaque to Raft. Empty for the no-op a new leader appends.
    bool operator==(const Entry&) const = default;
};

// The state after applying everything up to `index`. It replaces those log entries.
struct Snapshot {
    Index index = 0;
    Term term = 0;
    std::string data;  // Opaque to Raft.
    bool operator==(const Snapshot&) const = default;
};

enum class MsgType : uint8_t {
    PreVote,       // "Would you vote for me in `term`?" Changes no state on either side.
    PreVoteReply,  // Granted: `term` echoes the proposal. Refused: the replier's own term.
    Vote,
    VoteReply,
    Append,       // Also the heartbeat, when it carries no entries.
    AppendReply,  // Also answers InstallSnapshot.
    InstallSnapshot,
};

struct Message {
    MsgType type = MsgType::PreVote;
    Term term = 0;
    bool granted = false;  // Replies: vote granted, or entries accepted.
    // Vote, PreVote: the candidate's last entry. Append: the entry just before `entries`.
    // InstallSnapshot: the last entry it covers.
    // AppendReply: `index` is the last matching entry if accepted, or the refused position.
    Index index = 0;
    Term log_term = 0;
    std::vector<Entry> entries = {};  // Append
    Index commit = 0;                 // Append: the leader's commit index.
    std::string data = {};            // InstallSnapshot
    uint64_t read_round = 0;  // Append, echoed in AppendReply: confirms leadership for reads.
    // Refused AppendReply: the conflicting term (0 if the log is too short) and where it starts.
    Term conflict_term = 0;
    Index conflict_index = 0;
    bool operator==(const Message&) const = default;
};

struct Envelope {
    NodeId to = 0;
    Message msg;
    bool operator==(const Envelope&) const = default;
};

enum class Role : uint8_t { Follower, PreCandidate, Candidate, Leader };

// One atomic change to durable state.
struct DurableWrite {
    HardState hard;
    // Replaces everything up to its index. `entries` then holds the whole rest of the log.
    std::optional<Snapshot> snapshot = {};
    Index first = 0;  // Replace the log from here on with `entries`. 0 leaves the log alone.
    std::vector<Entry> entries = {};
    bool operator==(const DurableWrite&) const = default;

    // Adds a later write, so that one trip to the disk covers both.
    void merge(DurableWrite later);
};

struct Ready {
    std::optional<DurableWrite> write;  // Must be durable before `messages` are sent.
    bool hard_state_changed = false;
    std::vector<Envelope> messages;
    bool installed = false;              // A leader's snapshot replaced the state machine.
    std::vector<uint64_t> reads;         // May be served once everything committed is applied.
    std::vector<uint64_t> failed_reads;  // Leadership was lost first.
};

// For the checker: what happened to the log since it last looked.
struct LogChange {
    Index first = 0;         // Entries from here on are new. 0: none.
    bool installed = false;  // A leader's snapshot replaced everything before them.
};

struct RaftConfig {
    NodeId id = 0;
    std::set<NodeId> members;  // Every member of the cluster, including `id`.
    SimTime heartbeat = 50'000;
    SimTime election_min = 150'000;
    SimTime election_max = 300'000;
    uint32_t max_batch = 64;  // Most entries in one message.
};

class Raft {
  public:
    // Starts, or restarts, from whatever was durable.
    Raft(RaftConfig cfg, HardState hard, std::vector<Entry> log, const Rng& rng, SimTime now,
         Snapshot snapshot = {});

    Ready tick(SimTime now);
    Ready receive(SimTime now, NodeId from, const Message& msg);
    // The `count` oldest outstanding writes are durable. Writes complete in order.
    Ready persisted(uint64_t count = 1);
    // Drops the log up to `index`, which must be committed. `data` is the state at that point.
    Ready compact(Index index, std::string data);
    // Leader only.
    Ready propose(std::string command);
    Ready read(SimTime now, uint64_t id);

    // The local time at which the next tick is needed.
    SimTime deadline() const;

    NodeId id() const { return cfg_.id; }
    Role role() const { return role_; }
    Term term() const { return hard_.term; }
    std::optional<NodeId> leader() const { return leader_; }
    Index commit() const { return commit_; }
    Index last_index() const { return snapshot_.index + log_.size(); }
    // The entry must be newer than the snapshot.
    const Entry& entry(Index index) const {
        return log_.at(static_cast<size_t>(index - snapshot_.index - 1));
    }
    const Snapshot& snapshot() const { return snapshot_; }

    LogChange take_log_change() { return std::exchange(unchecked_, {}); }

  private:
    struct Peer {
        Index next = 1;   // The next entry to send.
        Index match = 0;  // Known to be durable there.
        uint64_t read_round = 0;
        // Set by a refusal: `next` is a guess, so it stays put until something is accepted.
        bool probing = false;
    };
    struct Read {
        uint64_t id = 0;
        uint64_t round = 0;
    };
    struct PendingWrite {
        Index first = 0;
        Index last = 0;
    };

    void on_message(SimTime now, NodeId from, const Message& msg);
    void on_append(SimTime now, NodeId from, const Message& msg);
    void accept_entries(const Message& msg, Message& reply);
    void install(const Message& msg);
    void drop_until(Index index);
    void on_append_reply(NodeId from, const Message& msg);
    void observe_term(SimTime now, Term term);
    void step_down(SimTime now);
    void start_pre_vote(SimTime now);
    void start_election(SimTime now);
    void become_leader(SimTime now);
    void reset_election_timer(SimTime now);
    void append(Entry entry);
    void send_append(NodeId to);
    void broadcast_append(SimTime now);
    void broadcast_vote_request(MsgType type, Term term);
    void advance_commit();
    void start_read(uint64_t id);
    void confirm_reads();
    // Works from the snapshot's index on.
    Term term_at(Index index) const {
        return index == snapshot_.index ? snapshot_.term : entry(index).term;
    }
    bool up_to_date(const Message& msg) const;
    bool is_majority(size_t count) const { return count * 2 > cfg_.members.size(); }
    Ready finish(const HardState& before);

    RaftConfig cfg_;
    Rng rng_;
    HardState hard_;
    Snapshot snapshot_;
    std::vector<Entry> log_;  // What follows the snapshot.
    Index commit_ = 0;
    Role role_ = Role::Follower;
    std::optional<NodeId> leader_;
    std::set<NodeId> votes_;  // Grants in the current pre-vote or vote round, including our own.
    SimTime election_deadline_ = 0;
    std::optional<SimTime> last_leader_contact_;

    std::deque<PendingWrite> pending_writes_;
    Index durable_ = 0;  // This much of the current log is on our own disk.

    // Leader only.
    std::map<NodeId, Peer> peers_;
    std::set<NodeId> heard_;  // Who has answered since the last quorum check.
    SimTime heartbeat_deadline_ = 0;
    uint64_t read_round_ = 0;
    std::vector<uint64_t> early_reads_;  // Waiting for this term's first commit.
    std::vector<Read> reads_;            // Waiting for a majority to confirm leadership.

    // Collected during one call, and handed over by finish().
    Index changed_from_ = 0;
    bool snapshot_changed_ = false;
    LogChange unchecked_;
    Ready out_;
};

}  // namespace faultline
