// Kinex (D3 Engine) — deterministic RNG (PCG32 XSH-RR). Same seed, same
// sequence on every platform. Seed it from the project seed.
#pragma once

#include <cstdint>

namespace d3 {
// Own inline namespace: D3 Physics and D3 Graphics have a different d3::Rng (d3/core/math.h).
// Same name in two libraries of one program = ODR clash (LNK2005 once both are linked).
inline namespace kinex {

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

}  // namespace kinex
}  // namespace d3
