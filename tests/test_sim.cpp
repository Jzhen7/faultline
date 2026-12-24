#include "check.h"
#include "sim/sim.h"

using namespace faultline;

namespace {

void same_seed_same_hash() {
    std::set<uint64_t> hashes;
    for (uint64_t seed = 0; seed < 50; ++seed) {
        const RunSpec spec = random_run(seed, seed % 2 == 0 ? 3 : 5, 5'000'000);
        const RunResult first = run(spec);
        CHECK(!first.violation);
        CHECK(first.hash == run(spec, true).hash);  // Tracing must not change the run.
        hashes.insert(first.hash);
    }
    CHECK(hashes.size() == 50);
}

void a_copied_simulation_continues_identically() {
    Simulation a(random_run(3, 5, 5'000'000));
    for (int i = 0; i < 500; ++i) CHECK(a.step());
    Simulation b = a;
    while (a.step()) {
    }
    while (b.step()) {
    }
    CHECK(a.result().hash == b.result().hash);
}

// A visitor's clicks must replay exactly, however the run was sliced into frames.
void injected_faults_replay_identically() {
    for (uint64_t seed = 0; seed < 50; ++seed) {
        RunSpec quiet = random_run(seed, 5, 5'000'000);
        quiet.script.clear();
        Simulation live(quiet);
        Rng clicks(seed);
        while (live.now() < 4'900'000) {
            live.advance_to(live.now() + clicks.range(1, 200'000));
            const auto node = static_cast<NodeId>(clicks.range(0, 4));
            const bool crash = clicks.chance(500'000);
            if (live.now() < 4'900'000) {
                CHECK(live.inject({0, crash ? FaultKind::Crash : FaultKind::Restart, node}));
            }
        }
        CHECK(!live.inject({0, FaultKind::Crash, 5}));
        while (live.step()) {
        }
        const RunResult replayed = run(live.spec());
        CHECK(!live.spec().script.empty());
        CHECK(!replayed.violation && replayed.hash == live.result().hash);
    }
}

void run_files_round_trip() {
    for (uint64_t seed = 0; seed < 50; ++seed) {
        const RunSpec spec = random_run(seed, 5, 5'000'000);
        const ParsedRun parsed = parse_run(to_text(spec));
        CHECK(parsed.error.empty() && parsed.version == kVersion && parsed.spec == spec);
    }
}

void bad_run_files_are_rejected() {
    for (const char* text :
         {"", "hello", "faultline-run m1\n", "faultline-run m1\nseed x\n",
          "faultline-run m1\nseed 1\nseed 2\n", "faultline-run m1\nseed 1\nnodes 4\n",
          "faultline-run m1\nseed 1\nnodes 4294967299\n", "faultline-run m1\nseed 1\nsurprise 1\n",
          "faultline-run m1\nseed 1\nfault 5 crash 9\n",
          "faultline-run m1\nseed 1\nfault 5 explode 1\n",
          "faultline-run m1\nseed 1\nfault 5 cut 1\n",
          "faultline-run m1\nseed 1\nfault 5 cut 1 1\n",
          "faultline-run m1\nseed 1\nfault 99999999999 crash 1\n",
          "faultline-run m1\nseed 1\nduration 18446744073709551616\n"}) {
        CHECK(!parse_run(text).error.empty());
    }
}

void crashing_the_leader_elects_another() {
    RunSpec spec;
    spec.seed = 1;
    spec.config.duration = 1'000'000;
    CHECK(run(spec).stats.elections == 1);
    // Whoever leads, crashing each node in turn hits the leader at least once.
    spec.config.duration = 6'000'000;
    for (uint32_t n = 0; n < 3; ++n) {
        spec.script.push_back({1'000'000 + n * 2'000'000ULL, FaultKind::Crash, n});
        spec.script.push_back({2'000'000 + n * 2'000'000ULL, FaultKind::Restart, n});
    }
    const RunResult r = run(spec);
    CHECK(!r.violation && r.stats.crashes == 3 && r.stats.elections >= 2);
}

void damaged_nodes_are_quarantined() {
    for (const FaultKind damage : {FaultKind::Corrupt, FaultKind::Wipe}) {
        uint64_t quarantined = 0;
        for (uint64_t seed = 0; seed < 20; ++seed) {
            RunSpec spec;
            spec.seed = seed;
            spec.config.duration = 4'000'000;
            spec.config.clients = 3;
            spec.config.snapshot_every = 20;
            spec.script = {{2'000'000, damage, 1},
                           {2'000'001, FaultKind::Crash, 1},
                           {2'100'000, FaultKind::Restart, 1}};
            const RunResult r = run(spec);
            CHECK(!r.violation && !r.inconclusive && r.stats.snapshots > 0);
            quarantined += r.stats.quarantined;
        }
        // Damage to one superblock copy, or to leftovers, is repaired instead.
        CHECK(damage == FaultKind::Wipe ? quarantined == 20 : quarantined > 5);
    }
}

}  // namespace

int main() {
    damaged_nodes_are_quarantined();
    same_seed_same_hash();
    a_copied_simulation_continues_identically();
    injected_faults_replay_identically();
    run_files_round_trip();
    bad_run_files_are_rejected();
    crashing_the_leader_elects_another();
}
