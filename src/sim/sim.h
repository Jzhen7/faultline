#pragma once
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "checker/invariants.h"
#include "node/node.h"
#include "sim/run_spec.h"
#include "sim/trace_hash.h"

namespace faultline {

struct Stats {
    uint64_t events = 0;
    uint64_t crashes = 0;
    uint64_t elections = 0;  // Terms that had a leader.
    uint64_t sim_time = 0;
};

struct RunResult {
    std::optional<Violation> violation;
    uint64_t failed_at = 0;  // Meaningful only with a violation.
    uint64_t hash = 0;
    Stats stats;
    std::vector<std::string> trace;  // Filled only on request.
};

// A whole cluster in one thread, with a fake clock, network and disk. It holds no pointers into
// itself, so copying a Simulation saves its state.
class Simulation {
  public:
    // The spec must pass validate().
    explicit Simulation(RunSpec spec, bool keep_trace = false);

    // Processes one event. Returns false once the run is over.
    bool step();
    const RunResult& result() const { return result_; }

    // For the browser: run everything up to and including `time`, then stop there.
    void advance_to(uint64_t time);
    // Injects a fault one microsecond from now and adds it to the script, so that replaying
    // spec() gives exactly the same run. Returns false if the run is over or the fault is bad.
    bool inject(FaultKind kind, NodeId node);

    struct InFlight {
        NodeId from = 0;
        NodeId to = 0;
        Message msg;
        uint64_t sent = 0;
        uint64_t arrives = 0;
    };
    std::vector<InFlight> in_flight() const;
    const RunSpec& spec() const { return spec_; }
    uint64_t now() const { return now_; }
    // Null while the node is down.
    const Raft* raft(NodeId id) const;

  private:
    enum class EventKind : uint8_t { Deliver, Timer, DiskDone, FaultInjected, Heal };
    struct Event {
        EventKind kind = EventKind::Heal;
        NodeId node = 0;
        NodeId from = 0;    // Deliver
        Message msg;        // Deliver
        uint64_t sent = 0;  // Deliver. For display only.
        uint64_t tag = 0;   // Timer: timer number. DiskDone: operation number.
        uint32_t life = 0;  // Timer and DiskDone: ignored if the node restarted since.
        FaultKind fault = FaultKind::Crash;
    };
    struct Machine {
        std::optional<Node> node;  // Empty while crashed.
        HardState durable;
        std::deque<Persist> writes;  // Issued but not yet confirmed.
        uint64_t disk_free_at = 0;
        uint64_t timer = 0;
        uint32_t life = 0;
        // Local time = clock_start + real time * clock_rate / 1,000,000.
        uint64_t clock_start = 0;
        uint64_t clock_rate = 1'000'000;
    };

    void schedule(uint64_t at, const Event& event);
    void schedule_fault(size_t index);
    void dispatch(const Event& event);
    void drive(NodeId id, const Input& input);
    void transmit(NodeId from, const Envelope& envelope);
    void crash(NodeId id);
    void start(NodeId id);
    void set_timer(NodeId id, SimTime local);
    SimTime local_time(const Machine& m) const;
    Node& running(NodeId id);  // The node must be up.
    bool settled() const;
    void fail(Violation violation);
    void record(uint64_t seq, const Event& event);

    RunSpec spec_;
    bool keep_trace_;
    uint64_t now_ = 0;
    // Faults are numbered by their place in the script, below every other event. A fault injected
    // by hand therefore sorts and hashes exactly as it does when the script is replayed.
    static constexpr uint64_t kHealSeq = 0xffff'ffff;
    uint64_t next_seq_ = kHealSeq + 1;
    // Ordered by (time, sequence number), so ties always break the same way.
    std::map<std::pair<uint64_t, uint64_t>, Event> queue_;
    std::vector<Machine> machines_;
    Rng network_rng_;
    Rng disk_rng_;
    bool healed_ = false;
    bool done_ = false;
    Invariants invariants_;
    TraceHash hash_;
    RunResult result_;
};

RunResult run(const RunSpec& spec, bool keep_trace = false);

// "seed nodes hash" for one standard run, used to compare platforms.
std::string hash_line(uint64_t seed);

}  // namespace faultline
