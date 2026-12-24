// The command line. This is the only file in the simulator that may use threads, files or a real
// clock. Each simulation still runs on a single thread.
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "sim/shrink.h"
#include "sim/sim.h"

using namespace faultline;

namespace {

constexpr const char* kUsage =
    "faultline-sim run    [--seed N] [--nodes 3|5] [--duration 60s] [--trace]\n"
    "faultline-sim fuzz   [--runs N] [--start N] [--jobs N] [--nodes 3|5] [--duration 10s]\n"
    "faultline-sim replay FILE [--trace]\n"
    "faultline-sim shrink FILE\n"
    "faultline-sim hashes [--runs N]\n";

using Options = std::map<std::string, std::string>;

unsigned long long ull(uint64_t v) { return v; }

uint64_t number(const std::string& text) {
    uint64_t value = 0;
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc() || ptr != end) throw std::runtime_error("not a number: " + text);
    return value;
}

uint64_t get(const Options& options, const std::string& key, uint64_t fallback) {
    const auto it = options.find(key);
    return it == options.end() ? fallback : number(it->second);
}

uint64_t get_duration(const Options& options, uint64_t fallback) {
    const auto it = options.find("duration");
    if (it == options.end()) return fallback;
    const std::string& text = it->second;
    const size_t unit_at = text.find_first_not_of("0123456789");
    const uint64_t value = number(text.substr(0, unit_at));
    const std::string unit = unit_at == std::string::npos ? "" : text.substr(unit_at);
    const uint64_t scale = unit == "us"   ? 1
                           : unit == "ms" ? 1'000
                           : unit == "s"  ? 1'000'000
                           : unit == "m"  ? 60'000'000
                                          : 0;
    if (scale == 0) throw std::runtime_error("duration needs a unit: us, ms, s or m");
    if (value > std::numeric_limits<uint64_t>::max() / scale) {
        throw std::runtime_error("duration is too long");
    }
    return value * scale;
}

RunSpec make_run(uint64_t seed, const Options& options, uint64_t default_duration) {
    const uint64_t nodes = get(options, "nodes", 3);
    if (nodes != 3 && nodes != 5) throw std::runtime_error("nodes must be 3 or 5");
    const uint64_t duration = get_duration(options, default_duration);
    RunSpec probe;
    probe.config.duration = duration;
    if (const std::string why = validate(probe); !why.empty()) throw std::runtime_error(why);
    return random_run(seed, static_cast<uint32_t>(nodes), duration);
}

RunSpec load(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::stringstream text;
    text << in.rdbuf();
    ParsedRun parsed = parse_run(text.str());
    if (!parsed.error.empty()) throw std::runtime_error(path + ": " + parsed.error);
    if (parsed.version != kVersion) {
        std::fprintf(stderr, "warning: recorded with version %s, this is %s\n",
                     parsed.version.c_str(), kVersion);
    }
    return parsed.spec;
}

void save(const std::filesystem::path& path, const RunSpec& spec) {
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << to_text(spec);
    if (!out.flush()) throw std::runtime_error("cannot write " + path.string());
}

int report(const RunSpec& spec, bool trace) {
    const RunResult r = run(spec, trace);
    for (const std::string& line : r.trace) std::puts(line.c_str());
    std::printf("hash %016llx  events %llu  elections %llu  crashes %llu  simulated %lluus\n",
                ull(r.hash), ull(r.stats.events), ull(r.stats.elections), ull(r.stats.crashes),
                ull(r.stats.sim_time));
    std::printf("client operations: %llu answered, %llu unknown\n", ull(r.stats.operations),
                ull(r.stats.unknown));
    if (r.inconclusive) {
        std::puts("INCONCLUSIVE: ran out of budget checking the client history");
        return 1;
    }
    if (!r.violation) {
        std::puts("PASS");
        return 0;
    }
    std::printf("FAIL %s at %lluus: %s\n", name(r.violation->kind), ull(r.failed_at),
                r.violation->detail.c_str());
    return 1;
}

int fuzz(const Options& options) {
    const uint64_t runs = get(options, "runs", 1'000);
    const uint64_t start = get(options, "start", 0);
    const uint64_t jobs = get(options, "jobs", 1);
    if (jobs == 0 || jobs > 256) throw std::runtime_error("jobs must be 1 to 256");
    make_run(start, options, 10'000'000);  // Reports bad options before any thread starts.

    const auto began = std::chrono::steady_clock::now();
    std::atomic<uint64_t> next{0};
    std::mutex mutex;
    Stats total;
    uint64_t failures = 0;
    uint64_t inconclusive = 0;
    const auto worker = [&] {
        Stats mine;
        for (uint64_t i = next++; i < runs; i = next++) {
            const RunSpec spec = make_run(start + i, options, 10'000'000);
            const RunResult r = run(spec);
            mine.events += r.stats.events;
            mine.elections += r.stats.elections;
            mine.crashes += r.stats.crashes;
            mine.quarantined += r.stats.quarantined;
            mine.snapshots += r.stats.snapshots;
            mine.operations += r.stats.operations;
            mine.unknown += r.stats.unknown;
            mine.sim_time += r.stats.sim_time;
            if (r.inconclusive) {
                const std::lock_guard lock(mutex);
                ++inconclusive;
                std::printf("INCONCLUSIVE seed %llu\n", ull(spec.seed));
            }
            if (!r.violation) continue;
            const std::lock_guard lock(mutex);
            if (++failures > 10) continue;
            const std::string path = "failures/" + std::to_string(spec.seed) + ".run";
            save(path, spec);
            std::printf("FAIL seed %llu: %s: %s\n  faultline-sim replay %s --trace\n",
                        ull(spec.seed), name(r.violation->kind), r.violation->detail.c_str(),
                        path.c_str());
        }
        const std::lock_guard lock(mutex);
        total.events += mine.events;
        total.elections += mine.elections;
        total.crashes += mine.crashes;
        total.quarantined += mine.quarantined;
        total.snapshots += mine.snapshots;
        total.operations += mine.operations;
        total.unknown += mine.unknown;
        total.sim_time += mine.sim_time;
    };
    std::vector<std::thread> threads;
    threads.reserve(jobs);
    for (uint64_t i = 0; i < jobs; ++i) threads.emplace_back(worker);
    for (std::thread& t : threads) t.join();

    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - began);
    std::printf(
        "%llu runs, %llu failed, %llu inconclusive. %llu events, %llu elections, %llu crashes, "
        "%llu quarantined, %llu snapshots, %llu operations answered, %llu unknown, %llu simulated "
        "seconds, %lld ms real time\n",
        ull(runs), ull(failures), ull(inconclusive), ull(total.events), ull(total.elections),
        ull(total.crashes), ull(total.quarantined), ull(total.snapshots), ull(total.operations),
        ull(total.unknown), ull(total.sim_time / 1'000'000), static_cast<long long>(took.count()));
    return failures + inconclusive == 0 ? 0 : 1;
}

int shrink_file(const std::string& path) {
    const RunSpec spec = load(path);
    const RunResult before = run(spec);
    if (!before.violation) {
        std::puts("this run passes, so there is nothing to shrink");
        return 1;
    }
    const RunSpec small = shrink(spec, before.violation->kind);
    const std::string out = path + ".min";
    save(out, small);
    std::printf("%zu faults -> %zu, %lluus -> %lluus, saved to %s\n", spec.script.size(),
                small.script.size(), ull(spec.config.duration), ull(small.config.duration),
                out.c_str());
    return 0;
}

int hashes(const Options& options) {
    const uint64_t runs = get(options, "runs", 40);
    for (uint64_t seed = 0; seed < runs; ++seed) {
        std::puts(hash_line(seed).c_str());
    }
    return 0;
}

int dispatch(const std::vector<std::string>& args) {
    if (args.empty()) throw std::runtime_error("no command given");
    const std::string& command = args[0];
    const bool takes_file = command == "replay" || command == "shrink";
    const std::map<std::string, std::vector<std::string>> allowed = {
        {"run", {"seed", "nodes", "duration", "trace"}},
        {"fuzz", {"runs", "start", "jobs", "nodes", "duration"}},
        {"replay", {"trace"}},
        {"shrink", {}},
        {"hashes", {"runs"}},
    };
    if (!allowed.contains(command)) throw std::runtime_error("unknown command: " + command);
    Options options;
    std::string file;
    for (size_t i = 1; i < args.size(); ++i) {
        if (takes_file && file.empty() && !args[i].starts_with("--")) {
            file = args[i];
            continue;
        }
        const std::string key = args[i].starts_with("--") ? args[i].substr(2) : "";
        const auto& known = allowed.at(command);
        if (std::find(known.begin(), known.end(), key) == known.end()) {
            throw std::runtime_error("unexpected argument: " + args[i]);
        }
        if (key == "trace") {
            options[key] = "1";
        } else if (++i < args.size()) {
            options[key] = args[i];
        } else {
            throw std::runtime_error("--" + key + " needs a value");
        }
    }
    if (takes_file && file.empty()) throw std::runtime_error(command + " needs a file");
    const bool trace = options.contains("trace");
    if (command == "run") {
        return report(make_run(get(options, "seed", 0), options, 60'000'000), trace);
    }
    if (command == "fuzz") return fuzz(options);
    if (command == "replay") return report(load(file), trace);
    if (command == "shrink") return shrink_file(file);
    return hashes(options);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return dispatch({argv + 1, argv + argc});
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n\n%s", e.what(), kUsage);
        return 2;
    }
}
