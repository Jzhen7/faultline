#pragma once
#include <deque>
#include <map>
#include <variant>

#include "kv/kv.h"
#include "raft/raft.h"

// One database node: a function of its state and one input. Still no real I/O.
//
// The node enforces the rule that a message is never sent before the state it depends on is
// durable. Raft says what to persist; the node holds messages back until the disk confirms.
namespace faultline {

using DiskOpId = uint64_t;

struct Tick {};
struct Receive {
    NodeId from = 0;
    Message msg;
};
struct DiskComplete {
    DiskOpId op = 0;
};
using Input = std::variant<Tick, Receive, Request, DiskComplete>;

// Stand-in for the real disk until milestone 4: applies one change to durable state atomically.
// Operations complete in the order they were issued.
struct Persist {
    DiskOpId op = 0;
    DurableWrite write;
};
// Local time of the next Tick. Replaces any earlier timer.
struct SetTimer {
    SimTime at = 0;
};
struct Reply {
    ClientId client = 0;
    uint64_t number = 0;
    std::optional<Result> result;  // Empty if this node is not the leader: ask elsewhere.
    std::optional<NodeId> leader;  // Where to ask, if known.
};
using Output = std::variant<Envelope, Persist, SetTimer, Reply>;

struct DurableState {
    HardState hard;
    std::vector<Entry> log;
    void apply(const DurableWrite& write);
};

class Node {
  public:
    Node(RaftConfig cfg, DurableState durable, const Rng& rng, SimTime now);

    std::vector<Output> step(SimTime now, const Input& input);

    const Raft& raft() const { return raft_; }
    const KvStore& kv() const { return kv_; }
    Index take_log_changes() { return raft_.take_log_changes(); }

  private:
    void on_request(SimTime now, const Request& request, std::vector<Output>& out);
    void handle(Ready ready, std::vector<Output>& out);
    void apply_committed(std::vector<Output>& out);
    void write_batch(std::vector<Output>& out);
    Reply redirect(const Request& request) const;

    struct Held {
        DiskOpId needs;
        Envelope envelope;
    };
    Raft raft_;
    KvStore kv_;
    Index applied_ = 0;
    // At most one write is in flight. Changes made meanwhile share the next one, so a slow disk
    // delays messages by two writes at most, however busy the node is.
    DiskOpId last_issued_ = 0;
    DiskOpId last_durable_ = 0;
    std::optional<DurableWrite> batch_;
    uint64_t batch_size_ = 0;  // How many Raft writes the batch covers.
    uint64_t in_flight_size_ = 0;
    std::deque<Held> held_;  // Messages waiting for the disk, oldest first.
    std::optional<SimTime> timer_;
    std::map<ClientId, uint64_t> waiting_;  // Writes to answer once applied.
    uint64_t next_read_ = 0;
    std::map<uint64_t, Request> reads_;
};

}  // namespace faultline
