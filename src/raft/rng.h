#pragma once
#include <array>
#include <cstdint>
#include <initializer_list>

namespace faultline {

// The project's only random number generator: xoshiro256**, seeded with SplitMix64. The algorithm
// is pinned: changing it changes the meaning of every recorded seed. Standard library
// distributions are banned because their results differ between compilers.
//
// C++ does not fix the order in which function arguments are evaluated, so never draw twice
// within one call expression. Use named variables.
class Rng {
  public:
    explicit Rng(uint64_t seed);
    explicit Rng(const std::array<uint64_t, 4>& state) : s_(state) {}

    // An independent stream for one purpose. Extra draws from one stream never shift another,
    // which keeps a run stable while its fault script is being shrunk.
    static Rng stream(uint64_t seed, std::initializer_list<uint64_t> path);

    uint64_t next();
    uint64_t range(uint64_t lo, uint64_t hi);  // Uniform in [lo, hi].
    bool chance(uint32_t ppm);                 // True with probability ppm in a million.

  private:
    std::array<uint64_t, 4> s_;
};

uint64_t splitmix64(uint64_t& state);

}  // namespace faultline
