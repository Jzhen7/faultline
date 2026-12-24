// Built once per deliberate bug. Proves that the simulator catches it and can shrink it.
#include "check.h"
#include "sim/shrink.h"
#include "sim/sim.h"

using namespace faultline;

int main() {
    constexpr uint64_t kSeeds = 10'000;
    for (uint64_t seed = 0; seed < kSeeds; ++seed) {
        const RunSpec spec = random_run(seed, 3, 10'000'000);
        const RunResult result = run(spec);
        if (!result.violation) continue;
        CHECK(result.violation->kind == ViolationKind::TwoLeaders);
        const RunSpec small = shrink(spec, ViolationKind::TwoLeaders);
        const RunResult again = run(small);
        CHECK(again.violation && again.violation->kind == ViolationKind::TwoLeaders);
        std::printf("caught at seed %llu: %s; shrunk from %zu faults to %zu\n",
                    static_cast<unsigned long long>(seed), result.violation->detail.c_str(),
                    spec.script.size(), small.script.size());
        return 0;
    }
    std::printf("NOT caught in %llu seeds\n", static_cast<unsigned long long>(kSeeds));
    return 1;
}
