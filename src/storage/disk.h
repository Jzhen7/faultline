#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "raft/rng.h"

// What the storage layer asks of a disk. Writes are requests, carried out by the simulator or a
// real server, so the core itself does no I/O.
namespace faultline {

struct FileWrite {
    std::string file;
    uint64_t offset = 0;
    std::string bytes;
    bool fresh = false;  // Replace the whole file.
};

// Carry out all of it, then sync. Nothing is durable until the sync completes; if the machine
// crashes first, any part of it may have happened.
struct DiskOp {
    std::vector<FileWrite> writes;
    std::vector<std::string> removes;
};

// Read access, used only while starting up.
class Disk {
  public:
    virtual ~Disk() = default;
    virtual std::optional<std::string> read(const std::string& file) const = 0;
    virtual std::vector<std::string> list() const = 0;
};

// A disk in memory, holding only what is durable.
class MemDisk final : public Disk {
  public:
    std::optional<std::string> read(const std::string& file) const override;
    std::vector<std::string> list() const override;

    void apply(const DiskOp& op);
    // Only the first `keep` bytes of the write arrive. Zero means that nothing happened.
    void apply_partly(const FileWrite& write, uint64_t keep);
    // A crash in the middle of an operation: each part of it happens fully, partly or not at all.
    void apply_torn(const DiskOp& op, Rng& rng);
    void wipe() { files_.clear(); }
    // Damages a few bytes of one file.
    void corrupt(Rng& rng);
    void flip(const std::string& file, uint64_t at);

  private:
    std::map<std::string, std::string> files_;
};

}  // namespace faultline
