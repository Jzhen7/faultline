#include "storage/disk.h"

#include <algorithm>
#include <iterator>

namespace faultline {

std::optional<std::string> MemDisk::read(const std::string& file) const {
    const auto it = files_.find(file);
    if (it == files_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> MemDisk::list() const {
    std::vector<std::string> names;
    names.reserve(files_.size());
    for (const auto& [name, bytes] : files_) names.push_back(name);
    return names;
}

void MemDisk::apply(const DiskOp& op) {
    for (const std::string& file : op.removes) files_.erase(file);
    for (const FileWrite& write : op.writes) apply_partly(write, write.bytes.size());
}

void MemDisk::apply_partly(const FileWrite& write, uint64_t keep) {
    if (keep == 0 && !write.bytes.empty()) return;
    std::string& file = files_[write.file];
    if (write.fresh) file.clear();
    const auto from = static_cast<size_t>(write.offset);
    const auto count = static_cast<size_t>(keep);
    // A gap, left by a wipe, reads as zeros.
    if (file.size() < from + count) file.resize(from + count, '\0');
    file.replace(from, count, write.bytes, 0, count);
}

void MemDisk::apply_torn(const DiskOp& op, Rng& rng) {
    for (const std::string& file : op.removes) {
        if (rng.chance(500'000)) files_.erase(file);
    }
    for (const FileWrite& write : op.writes) {
        const uint64_t what = rng.range(0, 2);
        const uint64_t size = write.bytes.size();
        apply_partly(write, what == 0 ? 0 : what == 1 ? size : rng.range(0, size));
    }
}

void MemDisk::corrupt(Rng& rng) {
    if (files_.empty()) return;
    const uint64_t which = rng.range(0, files_.size() - 1);
    std::string& bytes = std::next(files_.begin(), static_cast<std::ptrdiff_t>(which))->second;
    if (bytes.empty()) return;
    const uint64_t count = rng.range(1, 8);
    const uint64_t from = rng.range(0, bytes.size() - 1);
    for (uint64_t at = from; at < std::min<uint64_t>(from + count, bytes.size()); ++at) {
        char& byte = bytes[static_cast<size_t>(at)];
        byte = static_cast<char>(static_cast<uint8_t>(byte) ^ rng.range(1, 255));
    }
}

void MemDisk::flip(const std::string& file, uint64_t at) {
    char& byte = files_.at(file).at(static_cast<size_t>(at));
    byte = static_cast<char>(static_cast<uint8_t>(byte) ^ 0x10U);
}

}  // namespace faultline
