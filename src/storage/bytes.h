#pragma once
#include <cstdint>
#include <string>
#include <string_view>

// Little-endian encoding, shared by the disk format, commands and snapshots.
namespace faultline {

inline void put_u64(std::string& out, uint64_t v) {
    for (uint32_t i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

inline void put_string(std::string& out, const std::string& s) {
    put_u64(out, s.size());
    out += s;
}

// Reads past the end return zeros and clear ok().
class ByteReader {
  public:
    explicit ByteReader(std::string_view bytes) : rest_(bytes) {}

    uint64_t u64() {
        const std::string_view raw = take(8);
        uint64_t v = 0;
        for (size_t i = 0; i < raw.size(); ++i) {
            v |= static_cast<uint64_t>(static_cast<uint8_t>(raw[i])) << (8 * i);
        }
        return v;
    }
    std::string_view take(uint64_t size) {
        if (size > rest_.size()) {
            ok_ = false;
            rest_ = {};
            return {};
        }
        const std::string_view taken = rest_.substr(0, static_cast<size_t>(size));
        rest_.remove_prefix(static_cast<size_t>(size));
        return taken;
    }
    std::string string() { return std::string(take(u64())); }

    bool ok() const { return ok_; }
    bool at_end() const { return rest_.empty(); }

  private:
    std::string_view rest_;
    bool ok_ = true;
};

}  // namespace faultline
