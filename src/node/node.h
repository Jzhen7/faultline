#pragma once
#include <map>
#include <variant>
#include <vector>

#include "kv/kv.h"
#include "raft/raft.h"
#include "storage/storage.h"

// One database node: a function of its state and one input. Still no real I/O.
//
// The node enforces the rule that a message is never sent before the state it depends on is
// durable. Raft says what to save; the node holds messages back until storage confirms.
namespace faultline {

struct Tick {};
struct Receive {
    NodeId from = 0;
    Message msg;
};
struct DiskComplete {};  // The one outstanding DiskOp is durable.
using Input = std::variant<Tick, Receive, Request, DiskComplete>;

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
using Output = std::variant<Envelope, DiskOp, SetTimer, Reply>;

struct NodeConfig {
    RaftConfig raft;
    uint32_t snapshot_every = 0;  // Entries between snapshots. 0: never.
};

class Node {
  public:
    // `recovered` must not report damage: such a node is quarantined and must not run.
    Node(NodeConfig cfg, Recovered recovered, const Rng& rng, SimTime now);

    // Call once, first. It may issue a repair of the disk.
    std::vector<Output> start();
    std::vector<Output> step(SimTime now, const Input& input);

    const Raft& raft() const { return raft_; }
    const KvStore& kv() const { return kv_; }
    Term durable_term() const { return durable_term_; }
    LogChange take_log_change() { return raft_.take_log_change(); }

  private:
    // What a batch of changes covers, to know which messages have to wait for it.
    struct Batch {
        DurableWrite write;
        uint64_t raft_writes = 0;
        bool hard_state = false;
    };
    struct Held {
        uint64_t batch;
        Envelope envelope;
    };

    void on_request(SimTime now, const Request& request, std::vector<Output>& out);
    void on_disk_complete(std::vector<Output>& out);
    void handle(Ready ready, std::vector<Output>& out);
    void apply_committed(std::vector<Output>& out);
    void maybe_snapshot(std::vector<Output>& out);
    void write_batch(std::vector<Output>& out);
    void set_timer(std::vector<Output>& out);
    uint64_t batch_needed(const Message& msg) const;
    Reply redirect(const Request& request) const;

    uint32_t snapshot_every_;
    Raft raft_;
    KvStore kv_;
    Index applied_ = 0;

    Storage storage_;
    std::optional<DiskOp> repair_;
    // At most one batch is being saved. Changes made meanwhile share the next one, so a slow disk
    // delays messages by two batches at most, however busy the node is. Batches are numbered.
    uint64_t saved_ = 0;
    Term durable_term_ = 0;
    std::optional<Batch> saving_;  // Number saved_ + 1.
    std::optional<Batch> next_;    // The one after.
    std::vector<Held> held_;       // Messages waiting for a batch, oldest first.

    std::optional<SimTime> timer_;
    std::map<ClientId, uint64_t> waiting_;  // Writes to answer once applied.
    uint64_t next_read_ = 0;
    std::map<uint64_t, Request> reads_;
};

}  // namespace faultline
