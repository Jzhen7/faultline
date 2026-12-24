#pragma once
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "raft/raft.h"
#include "storage/disk.h"

// The write-ahead log, superblock and snapshots. DESIGN.md describes the format and why a crash is
// safe at every step.
namespace faultline {

uint32_t crc32c(std::string_view bytes);

struct Superblock {
    uint64_t generation = 0;
    HardState hard;
    uint64_t log_file = 0;    // The number in the file's name.
    uint64_t log_length = 0;  // Bytes that are durable. Anything after them is not part of the log.
    uint64_t snapshot_file = 0;  // 0: no snapshot.
    Index snapshot_index = 0;
    Term snapshot_term = 0;
    uint64_t snapshot_size = 0;
    uint32_t snapshot_crc = 0;
};

// Saves one batch at a time. Each batch takes up to three disk operations: the data, then
// superblock A, then superblock B. Only after the last one is the batch durable.
class Storage {
  public:
    explicit Storage(Superblock superblock) : super_(superblock) {}

    // Starts saving a batch and returns the first operation. The previous one must be finished.
    DiskOp begin(const DurableWrite& batch);
    // The last operation completed. Returns the next one, or nothing once the batch is durable.
    std::optional<DiskOp> completed();

  private:
    Superblock super_;
    std::deque<DiskOp> steps_;
    std::vector<std::string> obsolete_;  // Removed along with the next batch.
};

// Prepares a new node's disk. Done once, when the cluster is created: a blank disk found later has
// lost data.
DiskOp format_disk();

struct Recovered {
    // Set if the node must be quarantined. Nothing else is meaningful then.
    std::string damage;
    HardState hard;
    Snapshot snapshot;
    std::vector<Entry> log;
    Superblock superblock;
    // Restores the second superblock copy and removes leftovers. Must complete before the node
    // says anything. Empty if there is nothing to do.
    std::optional<DiskOp> repair;
};
Recovered recover(const Disk& disk);

}  // namespace faultline
