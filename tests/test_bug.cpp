// Built once per deliberate bug. Proves that the simulator catches it and can shrink it.
// Usage: test_bug_X FIRST_SEED. Starting near a seed known to catch the bug keeps this quick; if
// the fault schedule changes, find a new one with `faultline-sim-X fuzz`.
#include <string>

#include "check.h"
#include "sim/shrink.h"
#include "sim/sim.h"

using namespace faultline;

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const uint64_t first = std::stoull(argv[1]);
    for (uint64_t seed = first; seed < first + 500; ++seed) {
        const RunSpec spec = random_run(seed, 3, 10'000'000);
        const RunResult result = run(spec);
        if (!result.violation || result.violation->kind == ViolationKind::NoProgress) continue;
        const ViolationKind kind = result.violation->kind;
        const RunSpec small = shrink(spec, kind);
        const RunResult again = run(small);
        CHECK(again.violation && again.violation->kind == kind);
        std::printf("caught at seed %s: %s: %s; shrunk from %s faults to %s\n",
                    std::to_string(seed).c_str(), name(kind), result.violation->detail.c_str(),
                    std::to_string(spec.script.size()).c_str(),
                    std::to_string(small.script.size()).c_str());
        return 0;
    }
    std::puts("NOT caught");
    return 1;
}
