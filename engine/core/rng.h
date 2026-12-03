// Kinex (D3 Engine) — deterministic RNG (PCG32 XSH-RR). Same seed, same
// sequence on every platform. Seed it from the project seed.
#pragma once

#include <cstdint>

namespace d3 {

class Rng {
 public:
  explicit Rng(std::uint64_t seed);

  std::uint32_t next_u32();
  // Uniform in [0, 1), 24-bit resolution.
  float next_float();
  // Uniform in [0, 1), 53-bit resolution.
  double next_double();

  std::uint64_t state() const { return state_; }

 private:
  std::uint64_t state_ = 0;
  static constexpr std::uint64_t kInc = 1442695040888963407ull;
};

}  // namespace d3
