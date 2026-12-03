// Kinex (D3 Engine) — fixed-step clock (default 60 Hz simulation).
#pragma once

#include <cstdint>

namespace d3 {

class FixedClock {
 public:
  // max_steps caps catch-up per frame; the leftover backlog is dropped.
  explicit FixedClock(double hz, int max_steps = 8);

  // Feed real elapsed time (seconds); returns how many fixed steps to run now.
  int steps_for(double dt);

  double step() const { return step_; }
  double hz() const { return hz_; }
  int max_steps() const { return max_steps_; }
  // Interpolation factor between the last two steps, in [0, 1).
  double alpha() const { return acc_ / step_; }
  std::uint64_t total_steps() const { return total_; }
  void reset() {
    acc_ = 0.0;
    total_ = 0;
  }

 private:
  double hz_;
  double step_;
  double acc_ = 0.0;
  int max_steps_;
  std::uint64_t total_ = 0;
};

}  // namespace d3
