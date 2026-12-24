#include "sim/run_spec.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <sstream>

#include "raft/rng.h"

namespace faultline {

namespace {

constexpr size_t kMaxFaults = 100'000;

struct Field {
    const char* name;
    uint32_t SimConfig::* small;
    uint64_t SimConfig::* large;
};
constexpr std::array kFields = {
    Field{"nodes", &SimConfig::nodes, nullptr},
    Field{"duration", nullptr, &SimConfig::duration},
    Field{"latency_min", nullptr, &SimConfig::latency_min},
    Field{"latency_max", nullptr, &SimConfig::latency_max},
    Field{"loss_ppm", &SimConfig::loss_ppm, nullptr},
    Field{"duplicate_ppm", &SimConfig::duplicate_ppm, nullptr},
    Field{"drift_ppm", &SimConfig::drift_ppm, nullptr},
    Field{"disk_min", nullptr, &SimConfig::disk_min},
    Field{"disk_max", nullptr, &SimConfig::disk_max},
    Field{"heartbeat", nullptr, &SimConfig::heartbeat},
    Field{"election_min", nullptr, &SimConfig::election_min},
    Field{"election_max", nullptr, &SimConfig::election_max},
    Field{"liveness_limit", nullptr, &SimConfig::liveness_limit},
};

bool parse_number(const std::string& word, uint64_t max, uint64_t& out) {
    const char* end = word.data() + word.size();
    const auto [ptr, ec] = std::from_chars(word.data(), end, out);
    return ec == std::errc() && ptr == end && out <= max;
}

bool set_field(SimConfig& config, const std::string& key, const std::string& word) {
    for (const Field& f : kFields) {
        if (key != f.name) continue;
        uint64_t value = 0;
        if (f.large != nullptr) {
            if (!parse_number(word, std::numeric_limits<uint64_t>::max(), value)) return false;
            config.*f.large = value;
        } else {
            if (!parse_number(word, std::numeric_limits<uint32_t>::max(), value)) return false;
            config.*f.small = static_cast<uint32_t>(value);
        }
        return true;
    }
    return false;
}

}  // namespace

const char* name(FaultKind kind) { return kind == FaultKind::Crash ? "crash" : "restart"; }

RunSpec random_run(uint64_t seed, uint32_t nodes, uint64_t duration) {
    RunSpec spec;
    spec.seed = seed;
    SimConfig& c = spec.config;
    c.nodes = nodes;
    c.duration = duration;
    Rng rng = Rng::stream(seed, {1});

    const uint64_t mood = rng.range(0, 2);  // 0 calm, 1 rough, 2 brutal
    if (mood > 0) {
        c.loss_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 20'000 : 250'000));
        c.duplicate_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 20'000 : 250'000));
        c.drift_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 1'000 : 50'000));
        c.disk_max = rng.range(1'000, mood == 1 ? 10'000 : 40'000);
        // Similar timeouts make nodes compete for the same term.
        if (rng.chance(500'000)) c.election_max = c.election_min + rng.range(1'000, 50'000);
    }

    const uint64_t gap_max = mood == 0 ? duration : mood == 1 ? 2'000'000 : 300'000;
    const uint64_t down_max = mood == 2 ? 300'000 : 2'000'000;
    uint64_t now = 0;
    while (true) {
        now += rng.range(1'000, std::max<uint64_t>(gap_max, 1'000));
        if (now >= duration || spec.script.size() + 2 > kMaxFaults) break;
        const auto node = static_cast<uint32_t>(rng.range(0, nodes - 1));
        // Half of the outages are very short: a node that is back within the same election is
        // the one that can do damage if it forgot something.
        const uint64_t down = rng.chance(500'000) ? rng.range(1, 10'000) : rng.range(1, down_max);
        spec.script.push_back({now, FaultKind::Crash, node});
        spec.script.push_back({std::min(now + down, duration), FaultKind::Restart, node});
    }
    std::stable_sort(spec.script.begin(), spec.script.end(),
                     [](const Fault& a, const Fault& b) { return a.at < b.at; });
    return spec;
}

std::string validate(const RunSpec& spec) {
    const SimConfig& c = spec.config;
    constexpr uint64_t kHour = 3'600'000'000;
    if (c.nodes != 3 && c.nodes != 5) return "nodes must be 3 or 5";
    if (c.duration == 0 || c.duration > kHour) return "duration must be within one hour";
    if (c.liveness_limit > kHour) return "liveness_limit is over one hour";
    if (c.latency_min > c.latency_max || c.latency_max > kHour) return "bad latency range";
    if (c.disk_min > c.disk_max || c.disk_max > kHour) return "bad disk latency range";
    if (c.election_min == 0 || c.election_min > c.election_max || c.election_max > kHour) {
        return "bad election timeout range";
    }
    if (c.heartbeat == 0 || c.heartbeat >= c.election_min) {
        return "heartbeat must be shorter than the election timeout";
    }
    if (c.loss_ppm > 1'000'000 || c.duplicate_ppm > 1'000'000) return "rate is over 100%";
    if (c.drift_ppm > 100'000) return "drift is over 10%";
    if (spec.script.size() > kMaxFaults) return "too many faults";
    for (const Fault& f : spec.script) {
        if (f.node >= c.nodes) return "fault names a node that does not exist";
        if (f.at > c.duration) return "fault is after the end of the run";
    }
    return "";
}

std::string to_text(const RunSpec& spec) {
    std::ostringstream out;
    out << "faultline-run " << kVersion << "\nseed " << spec.seed << "\n";
    for (const Field& f : kFields) {
        out << f.name << " ";
        if (f.large != nullptr) {
            out << spec.config.*f.large;
        } else {
            out << spec.config.*f.small;
        }
        out << "\n";
    }
    for (const Fault& f : spec.script) {
        out << "fault " << f.at << " " << name(f.kind) << " " << f.node << "\n";
    }
    return out.str();
}

ParsedRun parse_run(const std::string& text) {
    ParsedRun run;
    std::set<std::string> seen;
    std::istringstream lines(text);
    std::string line;
    int number = 0;
    const auto fail = [&](const std::string& why) {
        run.error = "line " + std::to_string(number) + ": " + why;
        return run;
    };
    while (std::getline(lines, line)) {
        ++number;
        line = line.substr(0, line.find('#'));
        std::istringstream split(line);
        std::vector<std::string> words;
        for (std::string word; split >> word;) words.push_back(word);
        if (words.empty()) continue;
        const std::string& key = words[0];
        if (run.version.empty()) {
            if (key != "faultline-run" || words.size() != 2) return fail("not a faultline run");
            run.version = words[1];
        } else if (key == "fault") {
            Fault f;
            uint64_t node = 0;
            if (words.size() != 4 ||
                !parse_number(words[1], std::numeric_limits<uint64_t>::max(), f.at) ||
                !parse_number(words[3], std::numeric_limits<uint32_t>::max(), node) ||
                (words[2] != "crash" && words[2] != "restart")) {
                return fail("bad fault");
            }
            f.kind = words[2] == "crash" ? FaultKind::Crash : FaultKind::Restart;
            f.node = static_cast<uint32_t>(node);
            if (run.spec.script.size() == kMaxFaults) return fail("too many faults");
            run.spec.script.push_back(f);
        } else {
            if (words.size() != 2 || !seen.insert(key).second) return fail("bad or repeated line");
            const bool ok =
                key == "seed"
                    ? parse_number(words[1], std::numeric_limits<uint64_t>::max(), run.spec.seed)
                    : set_field(run.spec.config, key, words[1]);
            if (!ok) return fail("bad setting '" + key + "'");
        }
    }
    if (run.version.empty()) return fail("empty file");
    if (!seen.contains("seed")) return fail("no seed");
    run.error = validate(run.spec);
    return run;
}

}  // namespace faultline
