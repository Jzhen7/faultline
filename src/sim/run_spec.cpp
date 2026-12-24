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
    Field{"max_batch", &SimConfig::max_batch, nullptr},
    Field{"snapshot_every", &SimConfig::snapshot_every, nullptr},
    Field{"clients", &SimConfig::clients, nullptr},
    Field{"keys", &SimConfig::keys, nullptr},
    Field{"think_max", nullptr, &SimConfig::think_max},
    Field{"retry_after", nullptr, &SimConfig::retry_after},
    Field{"give_up_after", nullptr, &SimConfig::give_up_after},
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

constexpr std::array kFaultNames = {"crash", "restart", "pause",   "resume",
                                    "cut",   "join",    "corrupt", "wipe"};

const char* name(FaultKind kind) { return kFaultNames.at(static_cast<size_t>(kind)); }

bool has_peer(FaultKind kind) { return kind == FaultKind::Cut || kind == FaultKind::Join; }

namespace {

// Cuts the links from every node in `side` to every other node, and back unless `one_way`.
void add_partition(RunSpec& spec, uint64_t from, uint64_t until, uint64_t side, bool one_way) {
    for (uint32_t a = 0; a < spec.config.nodes; ++a) {
        for (uint32_t b = 0; b < spec.config.nodes; ++b) {
            const bool a_in = ((side >> a) & 1) == 1;
            const bool b_in = ((side >> b) & 1) == 1;
            if (a_in == b_in || (one_way && b_in)) continue;
            spec.script.push_back({from, FaultKind::Cut, a, b});
            spec.script.push_back({until, FaultKind::Join, a, b});
        }
    }
}

}  // namespace

RunSpec random_run(uint64_t seed, uint32_t nodes, uint64_t duration) {
    RunSpec spec;
    spec.seed = seed;
    SimConfig& c = spec.config;
    c.nodes = nodes;
    c.duration = duration;
    Rng rng = Rng::stream(seed, {1});

    const uint64_t mood = rng.range(0, 4);
    // 0 calm, 1 rough, 2 brutal, 3 musical chairs, 4 election storm
    if (mood > 0) {
        c.loss_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 20'000 : 250'000));
        c.duplicate_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 20'000 : 250'000));
        c.drift_ppm = static_cast<uint32_t>(rng.range(0, mood == 1 ? 1'000 : 50'000));
        c.disk_max = rng.range(1'000, mood == 1 ? 10'000 : 40'000);
        // Similar timeouts make nodes compete for the same term.
        if (rng.chance(500'000)) c.election_max = c.election_min + rng.range(1'000, 50'000);
    }

    c.clients = static_cast<uint32_t>(rng.range(2, 5));
    c.keys = static_cast<uint32_t>(rng.range(1, 3));
    c.think_max = rng.range(1'000, 100'000);
    if (rng.chance(300'000)) c.max_batch = static_cast<uint32_t>(rng.range(1, 4));

    if (mood == 3) {
        // Isolate one node after another, so that leadership keeps moving between nodes whose logs
        // have drifted apart, and let them catch up only one or two entries at a time.
        c.loss_ppm = 0;
        c.max_batch = static_cast<uint32_t>(rng.range(1, 2));
        c.think_max = rng.range(1'000, 20'000);
        c.clients = 5;
        const uint64_t longest = rng.range(300'000, 900'000);
        for (uint64_t at = rng.range(1, longest); at < duration;) {
            const auto node = static_cast<uint32_t>(rng.range(0, nodes - 1));
            const uint64_t until = std::min(at + rng.range(50'000, longest), duration);
            if (rng.chance(200'000)) {
                spec.script.push_back({at, FaultKind::Crash, node});
                spec.script.push_back({until, FaultKind::Restart, node});
            } else {
                add_partition(spec, at, until, uint64_t{1} << node, false);
            }
            at = until + rng.range(0, 30'000);
            if (spec.script.size() + 40 > kMaxFaults) break;
        }
    }

    if (mood == 4) {
        // Nodes compete for the same term, and restart in the middle of voting.
        c.election_max = c.election_min + rng.range(1'000, 10'000);
        c.disk_max = rng.range(200, 1'000);
        c.loss_ppm = 0;
        const uint64_t gap = rng.range(20'000, 200'000);
        for (uint64_t at = rng.range(1, gap); at < duration; at += rng.range(1'000, gap)) {
            const auto node = static_cast<uint32_t>(rng.range(0, nodes - 1));
            const uint64_t until = std::min(at + rng.range(1, 3'000), duration);
            spec.script.push_back({at, FaultKind::Crash, node});
            spec.script.push_back({until, FaultKind::Restart, node});
            if (spec.script.size() + 40 > kMaxFaults) break;
        }
    }

    const uint64_t gap_max = mood == 0 ? duration : mood == 1 ? 2'000'000 : 400'000;
    const uint64_t length_max = mood == 2 ? 600'000 : 2'000'000;
    uint64_t now = 0;
    while (mood < 3) {
        now += rng.range(1'000, std::max<uint64_t>(gap_max, 1'000));
        if (now >= duration || spec.script.size() + 40 > kMaxFaults) break;
        const auto node = static_cast<uint32_t>(rng.range(0, nodes - 1));
        // Half of the faults are very short: a node that is back within the same election is the
        // one that can do damage if it forgot something.
        const uint64_t length =
            rng.chance(500'000) ? rng.range(1, 10'000) : rng.range(1, length_max);
        const uint64_t until = std::min(now + length, duration);
        const uint64_t what = rng.range(0, 9);
        if (what < 5) {
            spec.script.push_back({now, FaultKind::Crash, node});
            spec.script.push_back({until, FaultKind::Restart, node});
        } else if (what < 6) {
            spec.script.push_back({now, FaultKind::Pause, node});
            spec.script.push_back({until, FaultKind::Resume, node});
        } else {
            const uint64_t side = rng.range(1, (uint64_t{1} << nodes) - 2);
            add_partition(spec, now, until, side, rng.chance(300'000));
        }
    }
    if (rng.chance(700'000)) c.snapshot_every = static_cast<uint32_t>(rng.range(1, 150));
    if (mood > 0 && rng.chance(600'000)) {
        // Damage any disks of a minority, as often as we like: that is within the guarantee.
        std::vector<uint32_t> victims;
        while (victims.size() < nodes / 2) {
            const auto node = static_cast<uint32_t>(rng.range(0, nodes - 1));
            if (std::find(victims.begin(), victims.end(), node) == victims.end()) {
                victims.push_back(node);
            }
        }
        const uint64_t count = rng.range(1, 4);
        for (uint64_t i = 0; i < count; ++i) {
            const uint32_t node = victims[static_cast<size_t>(rng.range(0, victims.size() - 1))];
            const uint64_t at = rng.range(1, duration);
            const FaultKind kind = rng.chance(750'000) ? FaultKind::Corrupt : FaultKind::Wipe;
            spec.script.push_back({at, kind, node});
            // Damage only shows at the next start.
            const uint64_t crash_at = std::min(at + rng.range(0, 50'000), duration);
            spec.script.push_back({crash_at, FaultKind::Crash, node});
            spec.script.push_back(
                {std::min(crash_at + rng.range(1, 300'000), duration), FaultKind::Restart, node});
        }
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
    if (c.max_batch == 0 || c.max_batch > 10'000) return "bad max_batch";
    if (c.clients > 100) return "too many clients";
    if (c.keys == 0 || c.keys > 1'000) return "bad number of keys";
    if (c.think_max > kHour || c.give_up_after > kHour) return "client time is over one hour";
    if (c.retry_after == 0 || c.retry_after > c.give_up_after) return "bad retry_after";
    if (spec.script.size() > kMaxFaults) return "too many faults";
    for (const Fault& f : spec.script) {
        if (f.node >= c.nodes || f.peer >= c.nodes) return "fault names a node that does not exist";
        if (has_peer(f.kind) && f.node == f.peer) return "a node has no link to itself";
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
        out << "fault " << f.at << " " << name(f.kind) << " " << f.node;
        if (has_peer(f.kind)) out << " " << f.peer;
        out << "\n";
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
            uint64_t peer = 0;
            constexpr uint64_t kMax32 = std::numeric_limits<uint32_t>::max();
            const auto kind = words.size() < 4
                                  ? kFaultNames.end()
                                  : std::find(kFaultNames.begin(), kFaultNames.end(), words[2]);
            if (kind == kFaultNames.end()) return fail("bad fault");
            f.kind = static_cast<FaultKind>(kind - kFaultNames.begin());
            if (words.size() != (has_peer(f.kind) ? 5U : 4U) ||
                !parse_number(words[1], std::numeric_limits<uint64_t>::max(), f.at) ||
                !parse_number(words[3], kMax32, node) ||
                (has_peer(f.kind) && !parse_number(words[4], kMax32, peer))) {
                return fail("bad fault");
            }
            f.node = static_cast<uint32_t>(node);
            f.peer = static_cast<uint32_t>(peer);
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
