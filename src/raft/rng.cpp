#include "raft/rng.h"

#include <bit>
#include <cassert>

namespace faultline {

__extension__ using u128 = unsigned __int128;

uint64_t splitmix64(uint64_t& state) {
    state += 0x9e3779b97f4a7c15U;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9U;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebU;
    return z ^ (z >> 31);
}

Rng::Rng(uint64_t seed) : s_{} {
    for (uint64_t& word : s_) word = splitmix64(seed);
}

Rng Rng::stream(uint64_t seed, std::initializer_list<uint64_t> path) {
    uint64_t mixed = splitmix64(seed);
    for (uint64_t part : path) {
        uint64_t state = mixed ^ (part * 0xd6e8feb86659fd93U);
        mixed = splitmix64(state);
    }
    return Rng(mixed);
}

uint64_t Rng::next() {
    const uint64_t result = std::rotl(s_[1] * 5, 7) * 9;
    const uint64_t t = s_[1] << 17;
    s_[2] ^= s_[0];
    s_[3] ^= s_[1];
    s_[1] ^= s_[2];
    s_[0] ^= s_[3];
    s_[2] ^= t;
    s_[3] = std::rotl(s_[3], 45);
    return result;
}

uint64_t Rng::range(uint64_t lo, uint64_t hi) {
    assert(lo <= hi);
    const u128 span = static_cast<u128>(hi - lo) + 1;
    return lo + static_cast<uint64_t>((static_cast<u128>(next()) * span) >> 64);
}

bool Rng::chance(uint32_t ppm) { return range(0, 999'999) < ppm; }

}  // namespace faultline
