#include "sim/shrink.h"

#include <algorithm>

#include "sim/sim.h"

namespace faultline {

RunSpec shrink(RunSpec best, ViolationKind kind) {
    const auto keep_if_failing = [&](const RunSpec& candidate) {
        if (candidate == best || !validate(candidate).empty()) return false;
        const RunResult result = run(candidate);
        if (!result.violation || result.violation->kind != kind) return false;
        best = candidate;
        return true;
    };

    bool improved = true;
    while (improved) {
        improved = false;

        // Safety failures: stop right after the failure.
        const RunResult result = run(best);
        if (kind != ViolationKind::NoProgress && result.failed_at + 1 < best.config.duration) {
            RunSpec c = best;
            c.config.duration = result.failed_at + 1;
            std::erase_if(c.script, [&](const Fault& f) { return f.at > c.config.duration; });
            improved |= keep_if_failing(c);
        }

        // Remove chunks of the script, halving the chunk size down to single faults.
        for (size_t chunk = std::max<size_t>(best.script.size() / 2, 1); chunk > 0; chunk /= 2) {
            for (size_t at = 0; at < best.script.size();) {
                RunSpec c = best;
                const auto first = c.script.begin() + static_cast<std::ptrdiff_t>(at);
                const size_t count = std::min(chunk, c.script.size() - at);
                c.script.erase(first, first + static_cast<std::ptrdiff_t>(count));
                if (keep_if_failing(c)) {
                    improved = true;
                } else {
                    at += chunk;
                }
            }
        }

        while (best.config.clients > 1) {
            RunSpec c = best;
            --c.config.clients;
            if (!keep_if_failing(c)) break;
            improved = true;
        }

        for (auto field :
             {&SimConfig::loss_ppm, &SimConfig::duplicate_ppm, &SimConfig::drift_ppm}) {
            RunSpec c = best;
            c.config.*field = 0;
            improved |= keep_if_failing(c);
        }
    }
    return best;
}

}  // namespace faultline
