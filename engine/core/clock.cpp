#include "core/clock.h"

#include <cmath>

namespace d3 {

FixedClock::FixedClock(double hz, int max_steps)
    : hz_(hz > 0.0 ? hz : 60.0), step_(1.0 / hz_), max_steps_(max_steps > 0 ? max_steps : 1) {}

int FixedClock::steps_for(double dt) {
  if (!(dt > 0.0) || std::isinf(dt)) return 0;
  acc_ += dt;
  // Small epsilon so 2 x (1/120) counts as one 1/60 step despite rounding.
  int n = static_cast<int>(std::floor(acc_ / step_ + 1e-9));
  if (n > max_steps_) {
    n = max_steps_;
    acc_ = 0.0;
  } else {
    acc_ -= n * step_;
    if (acc_ < 0.0) acc_ = 0.0;
  }
  total_ += static_cast<std::uint64_t>(n);
  return n;
}

}  // namespace d3
