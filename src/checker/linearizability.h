#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "kv/kv.h"

// Decides whether a client history could have come from a single copy of the data, with each
// operation taking effect at one instant between its start and its end.
namespace faultline {

struct Operation {
    ClientId client = 0;
    Op op;
    // Positions in the order the simulator saw things happen. All are distinct.
    uint64_t started = 0;
    std::optional<uint64_t> finished;  // Empty if the outcome is unknown.
    Result result;                     // Meaningful only if finished.
};

enum class Verdict : uint8_t { Linearizable, NotLinearizable, Inconclusive };

struct LinearizabilityResult {
    Verdict verdict = Verdict::Linearizable;
    std::string key;  // The first key that is not proven linearizable.
};

// Checks one key at a time, with at most `budget` search steps for each.
LinearizabilityResult check_linearizable(const std::vector<Operation>& history, uint64_t budget);

}  // namespace faultline
