#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Everything that determines a run: code version, config, seed and fault script.
namespace faultline {

inline constexpr const char* kVersion = "m4";

struct SimConfig {
    uint32_t nodes = 3;
    uint64_t duration = 10'000'000;  // All times are in microseconds.
    uint64_t latency_min = 1'000;
    uint64_t latency_max = 20'000;
    uint32_t loss_ppm = 0;
    uint32_t duplicate_ppm = 0;
    uint32_t drift_ppm = 0;  // Each clock runs fast or slow by at most this much.
    uint64_t disk_min = 100;
    uint64_t disk_max = 5'000;
    uint64_t heartbeat = 50'000;
    uint64_t election_min = 150'000;
    uint64_t election_max = 300'000;
    uint32_t max_batch = 64;      // Most log entries in one message.
    uint32_t snapshot_every = 0;  // Entries between snapshots. 0: never.
    uint32_t clients = 0;
    uint32_t keys = 3;
    uint64_t think_max = 50'000;         // Longest pause between a client's operations.
    uint64_t retry_after = 300'000;      // A client asks again after this long without an answer.
    uint64_t give_up_after = 1'500'000;  // Then the outcome is unknown, and the client moves on.
    // After the run every fault is healed, and the cluster must accept a new write in this time.
    uint64_t liveness_limit = 5'000'000;
    bool operator==(const SimConfig&) const = default;
};

enum class FaultKind : uint8_t {
    Crash,
    Restart,
    Pause,  // The process stops running but loses nothing.
    Resume,
    Cut,  // Messages from `node` to `peer` are lost. The other direction still works.
    Join,
    Corrupt,  // Damages a few bytes on the disk.
    Wipe,     // Loses everything on the disk. A running process does not notice.
};

struct Fault {
    uint64_t at = 0;
    FaultKind kind = FaultKind::Crash;
    uint32_t node = 0;
    uint32_t peer = 0;  // Cut and Join only.
    bool operator==(const Fault&) const = default;
};

struct RunSpec {
    uint64_t seed = 0;
    SimConfig config;
    std::vector<Fault> script;
    bool operator==(const RunSpec&) const = default;
};

const char* name(FaultKind kind);
bool has_peer(FaultKind kind);

// Picks a calm, rough or brutal configuration and writes out its fault script in full.
RunSpec random_run(uint64_t seed, uint32_t nodes, uint64_t duration);

// Empty if the run is usable, otherwise the reason it is not.
std::string validate(const RunSpec& spec);

std::string to_text(const RunSpec& spec);

struct ParsedRun {
    RunSpec spec;
    std::string version;
    std::string error;  // Empty on success.
};
ParsedRun parse_run(const std::string& text);

}  // namespace faultline
