#include "storage/storage.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <utility>

#include "storage/bytes.h"

namespace faultline {

namespace {

constexpr uint64_t kMagic = 0x31454e494c544c46;  // "FLTLINE1"
constexpr const char* kSuperA = "super.a";
constexpr const char* kSuperB = "super.b";
constexpr uint64_t kEntryRecord = 1;
constexpr uint64_t kRecordHeader = 32;  // Payload length, type, term, index.
constexpr uint64_t kChecksum = 8;

std::string log_name(uint64_t number) { return "log." + std::to_string(number); }
std::string snapshot_name(uint64_t number) { return "snapshot." + std::to_string(number); }

std::string encode(const Superblock& s) {
    std::string out;
    put_u64(out, kMagic);
    put_u64(out, s.generation);
    put_u64(out, s.hard.term);
    put_u64(out, s.hard.voted_for ? uint64_t{*s.hard.voted_for} + 1 : 0);
    put_u64(out, s.log_file);
    put_u64(out, s.log_length);
    put_u64(out, s.snapshot_file);
    put_u64(out, s.snapshot_index);
    put_u64(out, s.snapshot_term);
    put_u64(out, s.snapshot_size);
    put_u64(out, s.snapshot_crc);
    put_u64(out, crc32c(out));
    return out;
}

std::optional<Superblock> decode_superblock(const std::optional<std::string>& bytes) {
    if (!bytes || bytes->size() < kChecksum) return std::nullopt;
    const std::string_view body = std::string_view(*bytes).substr(0, bytes->size() - kChecksum);
    ByteReader in(*bytes);
    if (in.u64() != kMagic) return std::nullopt;
    Superblock s;
    s.generation = in.u64();
    s.hard.term = in.u64();
    if (const uint64_t vote = in.u64(); vote != 0) s.hard.voted_for = static_cast<NodeId>(vote - 1);
    s.log_file = in.u64();
    s.log_length = in.u64();
    s.snapshot_file = in.u64();
    s.snapshot_index = in.u64();
    s.snapshot_term = in.u64();
    s.snapshot_size = in.u64();
    s.snapshot_crc = static_cast<uint32_t>(in.u64());
    if (in.u64() != crc32c(body) || !in.ok() || !in.at_end()) return std::nullopt;
    return s;
}

void put_record(std::string& out, Index index, const Entry& entry) {
    std::string record;
    put_u64(record, entry.command.size());
    put_u64(record, kEntryRecord);
    put_u64(record, entry.term);
    put_u64(record, index);
    record += entry.command;
    put_u64(record, crc32c(record));
    out += record;
}

// Replays records. A record for a position that is already filled replaces it and everything after
// it, which is how conflicting entries are truncated. Returns how many bytes were good.
uint64_t replay(std::string_view bytes, Index snapshot_index, std::vector<Entry>& log) {
    uint64_t good = 0;
    while (good < bytes.size()) {
        const std::string_view rest = bytes.substr(static_cast<size_t>(good));
        ByteReader in(rest);
        const uint64_t size = in.u64();
        const uint64_t type = in.u64();
        Entry entry;
        entry.term = in.u64();
        const Index index = in.u64();
        entry.command = std::string(in.take(size));
        const uint64_t checksum = in.u64();
        if (!in.ok() || type != kEntryRecord) break;
        const uint64_t covered = kRecordHeader + size;
        if (checksum != crc32c(rest.substr(0, static_cast<size_t>(covered)))) break;
        if (index <= snapshot_index || index > snapshot_index + log.size() + 1) break;
        log.resize(static_cast<size_t>(index - snapshot_index - 1));
        log.push_back(std::move(entry));
        good += covered + kChecksum;
    }
    return good;
}

FileWrite write_superblock(const char* file, const Superblock& s) {
    return {file, 0, encode(s), false};
}

}  // namespace

uint32_t crc32c(std::string_view bytes) {
    static constexpr auto kTable = [] {
        std::array<uint32_t, 256> table{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int bit = 0; bit < 8; ++bit) v = (v >> 1) ^ ((v & 1) != 0 ? 0x82f63b78U : 0U);
            table[i] = v;
        }
        return table;
    }();
    uint32_t crc = 0xffffffffU;
    for (char c : bytes) crc = (crc >> 8) ^ kTable[(crc ^ static_cast<uint8_t>(c)) & 0xffU];
    return ~crc;
}

DiskOp Storage::begin(const DurableWrite& batch) {
    assert(steps_.empty());
    ++super_.generation;
    super_.hard = batch.hard;
    DiskOp data;
    data.removes = std::exchange(obsolete_, {});
    std::string records;
    for (size_t i = 0; i < batch.entries.size(); ++i) {
        put_record(records, batch.first + i, batch.entries[i]);
    }
    if (batch.snapshot) {
        // New files, so the ones in use stay intact until both superblocks have moved on.
        obsolete_.push_back(log_name(super_.log_file));
        if (super_.snapshot_file != 0) obsolete_.push_back(snapshot_name(super_.snapshot_file));
        super_.log_file = super_.generation;
        super_.log_length = records.size();
        super_.snapshot_file = super_.generation;
        super_.snapshot_index = batch.snapshot->index;
        super_.snapshot_term = batch.snapshot->term;
        super_.snapshot_size = batch.snapshot->data.size();
        super_.snapshot_crc = crc32c(batch.snapshot->data);
        data.writes.push_back({snapshot_name(super_.snapshot_file), 0, batch.snapshot->data, true});
        data.writes.push_back({log_name(super_.log_file), 0, std::move(records), true});
    } else if (!records.empty()) {
        const uint64_t size = records.size();
        data.writes.push_back(
            {log_name(super_.log_file), super_.log_length, std::move(records), false});
        super_.log_length += size;
    }
    if (!data.writes.empty() || !data.removes.empty()) steps_.push_back(std::move(data));
    steps_.push_back({{write_superblock(kSuperA, super_)}, {}});
    steps_.push_back({{write_superblock(kSuperB, super_)}, {}});
    return steps_.front();
}

std::optional<DiskOp> Storage::completed() {
    if (!steps_.empty()) steps_.pop_front();  // Empty after a repair, which has only one step.
    if (steps_.empty()) return std::nullopt;
    return steps_.front();
}

DiskOp format_disk() {
    Superblock s;
    s.generation = 1;
    s.log_file = 1;
    return {
        {{log_name(1), 0, "", true}, write_superblock(kSuperA, s), write_superblock(kSuperB, s)},
        {}};
}

Recovered recover(const Disk& disk) {
    Recovered r;
    const std::optional<std::string> raw_a = disk.read(kSuperA);
    const std::optional<std::string> raw_b = disk.read(kSuperB);
    const std::optional<Superblock> a = decode_superblock(raw_a);
    const std::optional<Superblock> b = decode_superblock(raw_b);
    if (!a && !b) {
        r.damage = "both superblock copies are missing or damaged";
        return r;
    }
    const bool use_a = a && (!b || a->generation >= b->generation);
    Superblock s = use_a ? *a : *b;

    if (s.snapshot_file != 0) {
        std::optional<std::string> data = disk.read(snapshot_name(s.snapshot_file));
        if (!data || data->size() < s.snapshot_size) {
            r.damage = "the snapshot is missing or cut short";
            return r;
        }
        data->resize(static_cast<size_t>(s.snapshot_size));
        if (crc32c(*data) != s.snapshot_crc) {
            r.damage = "the snapshot is damaged";
            return r;
        }
        r.snapshot = {s.snapshot_index, s.snapshot_term, std::move(*data)};
    }

    const std::string log = disk.read(log_name(s.log_file)).value_or("");
    // Bytes past the durable length are an unfinished write that nobody was told about.
    const std::string_view durable =
        std::string_view(log).substr(0, static_cast<size_t>(s.log_length));
    const uint64_t good = replay(durable, s.snapshot_index, r.log);
    if (good != s.log_length) {
#ifdef FAULTLINE_BUG_TRUNCATE_CORRUPT
        s.log_length = good;
        ++s.generation;
#else
        r.damage = "the log is damaged at byte " + std::to_string(good);
        return r;
#endif
    }
    r.hard = s.hard;
    r.superblock = s;

    DiskOp repair;
    const std::string want = encode(s);
    if (raw_a != want) repair.writes.push_back(write_superblock(kSuperA, s));
    if (raw_b != want) repair.writes.push_back(write_superblock(kSuperB, s));
    for (const std::string& file : disk.list()) {
        // Until the repair is done, the other copy may still need these. It never will if it is
        // already equal.
        if (repair.writes.empty() && file != kSuperA && file != kSuperB &&
            file != log_name(s.log_file) &&
            (s.snapshot_file == 0 || file != snapshot_name(s.snapshot_file))) {
            repair.removes.push_back(file);
        }
    }
    if (!repair.writes.empty() || !repair.removes.empty()) r.repair = std::move(repair);
    return r;
}

}  // namespace faultline
