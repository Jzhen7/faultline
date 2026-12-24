#pragma once
#include <cstdint>
#include <string>

namespace faultline {

// FNV-1a, 64-bit. Accepts only fixed-width types, so a size_t cannot slip in on platforms where
// it is a distinct type (it is one on wasm32).
class TraceHash {
  public:
    void add(uint8_t v) { value_ = (value_ ^ v) * 0x100000001b3U; }
    void add(uint32_t v) { add_bytes(v, 4); }
    void add(uint64_t v) { add_bytes(v, 8); }
    void add(const std::string& s) {
        add(uint64_t{s.size()});
        for (char c : s) add(static_cast<uint8_t>(c));
    }
    template <class T>
    void add(T) = delete;
    uint64_t value() const { return value_; }

  private:
    void add_bytes(uint64_t v, int count) {
        for (int i = 0; i < count; ++i) add(static_cast<uint8_t>(v >> (8 * i)));
    }
    uint64_t value_ = 0xcbf29ce484222325U;
};

}  // namespace faultline
