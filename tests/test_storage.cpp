#include "check.h"
#include "storage/storage.h"

using namespace faultline;

namespace {

struct State {
    HardState hard;
    Snapshot snapshot;
    std::vector<Entry> log;
    bool operator==(const State&) const = default;
};

State after(State s, const DurableWrite& w) {
    s.hard = w.hard;
    if (w.snapshot) {
        s.snapshot = *w.snapshot;
        s.log = w.entries;
    } else if (w.first != 0) {
        s.log.resize(static_cast<size_t>(w.first - s.snapshot.index - 1));
        s.log.insert(s.log.end(), w.entries.begin(), w.entries.end());
    }
    return s;
}

State state_of(const Recovered& r) { return {r.hard, r.snapshot, r.log}; }

// Appends, a leader conflict that truncates, a vote alone, and two snapshots.
std::vector<DurableWrite> history() {
    return {
        {{1, 0}, {}, 1, {{1, ""}, {1, "a"}, {1, "b"}}},
        {{2, 1}, {}, 2, {{2, "c"}}},  // Replaces entries 2 and 3.
        {{3, std::nullopt}, {}, 0, {}},
        {{3, 2}, {}, 3, {{3, "d"}, {3, "eeeeeeeeee"}}},
        {{3, 2}, Snapshot{3, 3, "state at 3"}, 4, {{3, "eeeeeeeeee"}}},
        {{4, 0}, {}, 4, {{4, "f"}}},  // Truncates just after a snapshot.
        {{4, 0}, Snapshot{4, 4, "state at 4"}, 5, {}},
        {{4, 0}, {}, 5, {{4, "g"}}},
    };
}

// Visits the ways an operation can be cut short: each write independently keeps 0 to all bytes.
void for_each_partial(const MemDisk& before, const DiskOp& op, size_t write, const auto& visit) {
    if (write == op.writes.size()) {
        visit(before);
        for (const std::string& file : op.removes) {
            MemDisk disk = before;
            disk.apply({{}, {file}});
            visit(disk);
        }
        return;
    }
    for (uint64_t keep = 0; keep <= op.writes[write].bytes.size(); ++keep) {
        MemDisk disk = before;
        disk.apply_partly(op.writes[write], keep);
        for_each_partial(disk, op, write + 1, visit);
    }
}

int crashes = 0;

// After a crash the node has either the old state or the new one, and the repair keeps it.
void check_crash(const MemDisk& disk, const State& old_state, const State& new_state) {
    ++crashes;
    const Recovered r = recover(disk);
    CHECK(r.damage.empty());
    CHECK(state_of(r) == old_state || state_of(r) == new_state);
    if (!r.repair) return;
    MemDisk repaired = disk;
    repaired.apply(*r.repair);
    CHECK(state_of(recover(repaired)) == state_of(r));
    // The repair can be interrupted too.
    for (const FileWrite& w : r.repair->writes) {
        for (const uint64_t keep : {uint64_t{1}, uint64_t{50}, uint64_t{w.bytes.size()}}) {
            MemDisk torn = disk;
            torn.apply_partly(w, keep);
            const Recovered again = recover(torn);
            CHECK(again.damage.empty() && state_of(again) == state_of(r));
        }
    }
}

void survives_a_crash_at_every_point() {
    MemDisk disk;
    disk.apply(format_disk());
    Storage storage(recover(disk).superblock);
    State state;
    CHECK(state_of(recover(disk)) == state);
    for (const DurableWrite& batch : history()) {
        const State next = after(state, batch);
        std::optional<DiskOp> op = storage.begin(batch);
        while (op) {
            for_each_partial(disk, *op, 0,
                             [&](const MemDisk& torn) { check_crash(torn, state, next); });
            disk.apply(*op);
            op = storage.completed();
        }
        // Acknowledged now, so only the new state will do.
        CHECK(state_of(recover(disk)) == next);
        state = next;
        // Carrying on after a restart works as well.
        const Recovered r = recover(disk);
        if (r.repair) disk.apply(*r.repair);
        storage = Storage(r.superblock);
    }
    CHECK(disk.list().size() == 4);  // Old logs and snapshots are gone.
}

void run_batch(Storage& storage, MemDisk& disk, const DurableWrite& batch) {
    std::optional<DiskOp> op = storage.begin(batch);
    while (op) {
        disk.apply(*op);
        op = storage.completed();
    }
}

// Whatever single byte is damaged, the node either recovers everything or refuses to start.
void notices_every_damaged_byte() {
    MemDisk disk;
    disk.apply(format_disk());
    Storage storage(recover(disk).superblock);
    State state;
    int refused = 0;
    for (const DurableWrite& batch : history()) {
        run_batch(storage, disk, batch);
        state = after(state, batch);
        for (const std::string& file : disk.list()) {
            for (uint64_t at = 0; at < disk.read(file)->size(); ++at) {
                MemDisk bad = disk;
                bad.flip(file, at);
                const Recovered r = recover(bad);
                if (r.damage.empty()) {
                    CHECK(state_of(r) == state);
                } else {
                    ++refused;
                }
            }
        }
    }
    CHECK(refused > 100);
}

void refuses_lost_disks() {
    CHECK(!recover(MemDisk{}).damage.empty());
    // A wiped disk under a running node: later writes must not make it look healthy.
    MemDisk disk;
    disk.apply(format_disk());
    Storage storage(recover(disk).superblock);
    run_batch(storage, disk, history()[0]);
    disk.wipe();
    CHECK(!recover(disk).damage.empty());
    for (const size_t next : {size_t{2}, size_t{3}}) {
        run_batch(storage, disk, history()[next]);
        CHECK(!recover(disk).damage.empty());
    }
}

}  // namespace

int main() {
    CHECK(crc32c("123456789") == 0xe3069283U);  // The published check value.
    survives_a_crash_at_every_point();
    notices_every_damaged_byte();
    refuses_lost_disks();
    std::printf("%d crash points\n", crashes);
}
