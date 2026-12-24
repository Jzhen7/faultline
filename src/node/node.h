#pragma once
#include <deque>
#include <variant>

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
using Input = std::variant<Tick, Receive, DiskComplete>;

// Milestone 1 stand-in for the real disk: replaces the durable state in one atomic step.
// Operations complete in the order they were issued.
struct Persist {
    DiskOpId op = 0;
    HardState state;
};
// Local time of the next Tick. Replaces any earlier timer.
struct SetTimer {
    SimTime at = 0;
};
using Output = std::variant<Envelope, Persist, SetTimer>;

class Node {
  public:
    Node(RaftConfig cfg, HardState durable, const Rng& rng, SimTime now);

    std::vector<Output> step(SimTime now, const Input& input);

    const Raft& raft() const { return raft_; }

  private:
    void handle(Ready ready, std::vector<Output>& out);

    struct Held {
        DiskOpId needs;
        Envelope envelope;
    };
    Raft raft_;
    DiskOpId last_issued_ = 0;
    DiskOpId last_durable_ = 0;
    std::deque<Held> held_;  // Messages waiting for the disk, oldest first.
    std::optional<SimTime> timer_;
};

}  // namespace faultline
