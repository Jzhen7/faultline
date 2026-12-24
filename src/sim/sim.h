#pragma once
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "checker/invariants.h"
#include "checker/linearizability.h"
#include "checker/trace_hash.h"
#include "node/node.h"
#include "sim/run_spec.h"

namespace faultline {

struct Stats {
    uint64_t events = 0;
    uint64_t crashes = 0;
    uint64_t quarantined = 0;  // Nodes that refused to start on a damaged disk.
    uint64_t snapshots = 0;    // Taken or received.
    uint64_t elections = 0;    // Terms that had a leader.
    uint64_t operations = 0;   // Client operations that got an answer.
    uint64_t unknown = 0;      // Client operations that did not.
    uint64_t sim_time = 0;
};

struct RunResult {
    std::optional<Violation> violation;
    uint64_t failed_at = 0;     // Meaningful only with a violation.
    bool inconclusive = false;  // The history was too hard to check. Not a pass.
    uint64_t hash = 0;
    Stats stats;
    std::vector<std::string> trace;  // Filled only on request.
};

// A whole cluster and its clients in one thread, with a fake clock, network and disk. It holds no
// pointers into itself, so copying a Simulation saves its state.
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
    // spec() gives exactly the same run. Its `at` is ignored. Returns false if the run is over
    // or the fault is bad.
    bool inject(Fault fault);

    struct InFlight {
        NodeId from = 0;
        NodeId to = 0;
        const Message* msg = nullptr;  // Valid until the simulation next changes.
        uint64_t sent = 0;
        uint64_t arrives = 0;
    };
    std::vector<InFlight> in_flight() const;
    const RunSpec& spec() const { return spec_; }
    uint64_t now() const { return now_; }
    bool quarantined(NodeId id) const { return machines_.at(id).quarantined; }
    // Null while the node is down or quarantined.
    const Raft* raft(NodeId id) const;

  private:
    enum class EventKind : uint8_t {
        Deliver,
        Timer,
        DiskDone,
        ClientRequest,
        ClientReply,
        ClientWake,
        FaultInjected,
        Heal,
    };
    struct Event {
        EventKind kind = EventKind::Heal;
        NodeId node = 0;       // The node it happens at. Unused for client events.
        NodeId from = 0;       // Deliver
        Message msg = {};      // Deliver
        uint64_t sent = 0;     // Deliver. For display only.
        uint64_t tag = 0;      // Timer and ClientWake: timer number.
        uint32_t life = 0;     // Timer and DiskDone: ignored if the node restarted since.
        Request request = {};  // ClientRequest
        Reply reply = {};      // ClientReply
        uint32_t client = 0;   // ClientReply and ClientWake
        FaultKind fault = FaultKind::Crash;
    };
    struct Machine {
        std::optional<Node> node;  // Empty while crashed.
        MemDisk disk;
        std::optional<DiskOp> writing;  // Issued but not yet confirmed.
        bool quarantined = false;
        Index snapshot_seen = 0;  // The newest snapshot shown to the checker.
        bool paused = false;
        std::vector<Event> backlog;  // What happened while paused.
        uint64_t timer = 0;
        uint32_t life = 0;
        // Local time = clock_start + real time * clock_rate / 1,000,000.
        uint64_t clock_start = 0;
        uint64_t clock_rate = 1'000'000;
    };
    // Sends one operation at a time, and repeats it until it is answered or too old.
    struct Client {
        Rng rng;
        Request request;
        std::optional<size_t> operation;  // Its place in history_ while in flight.
        NodeId target = 0;
        bool redirected = false;  // Waiting a moment before asking `target` instead.
        uint64_t give_up_at = 0;
        uint64_t timer = 0;
        std::map<std::string, std::optional<std::string>> last_seen;
    };

    void schedule(uint64_t at, Event event);
    void schedule_fault(size_t index);
    void dispatch(const Event& event);
    void dispatch_fault(const Event& event);
    void drive(NodeId id, const Input& input);
    void carry_out(NodeId id, std::vector<Output> outputs);
    void check_log(NodeId id);
    // Applies loss, duplication and delay.
    void transmit(const Event& event);
    void crash(NodeId id);
    void start(NodeId id);
    void resume(NodeId id);
    void heal();
    void set_timer(NodeId id, SimTime local);
    SimTime local_time(const Machine& m) const;
    Node& running(NodeId id);  // The node must be up.

    void client_wake(uint32_t id);
    void client_reply(uint32_t id, const Reply& reply);
    void client_start(uint32_t id);
    void client_send(uint32_t id);
    void client_sleep(uint32_t id, uint64_t delay);
    void client_finish(uint32_t id);  // The operation is over, answered or not.

    bool settled() const;
    void finish();
    void check(const std::optional<Violation>& violation);
    void record(uint64_t at, uint64_t seq, const Event& event);
    std::string describe(const Event& event) const;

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
    std::vector<Client> clients_;
    std::set<std::pair<NodeId, NodeId>> cut_;  // Links that lose everything, as (from, to).
    Rng network_rng_;
    Rng disk_rng_;
    bool healed_ = false;
    bool done_ = false;
    Invariants invariants_;
    std::vector<Operation> history_;
    uint64_t next_moment_ = 0;   // Orders the starts and ends in history_.
    size_t healed_history_ = 0;  // Where the operations started after healing begin.
    bool wrote_after_healing_ = false;
    TraceHash hash_;
    RunResult result_;
};

RunResult run(const RunSpec& spec, bool keep_trace = false);

// "seed nodes hash" for one standard run, used to compare platforms.
std::string hash_line(uint64_t seed);

}  // namespace faultline
