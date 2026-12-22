// Simulation pacing against the frame budget. See sim_pacer.h.
#include "runtime/sim_pacer.h"

#include <algorithm>
#include <cmath>

namespace d3 {

double sim_step_budget_s(double target_fps) {
  if (!(target_fps > 0.0) || std::isinf(target_fps)) target_fps = 60.0;
  return kSimBudgetShare / target_fps;
}

SimPacer::SimPacer(double hz, double budget_s)
    : step_(1.0 / (hz > 0.0 ? hz : 60.0)), budget_s_(budget_s > 0.0 ? budget_s : sim_step_budget_s(60.0)) {}

int SimPacer::begin_frame(double dt) {
  dt_ = (dt > 0.0 && !std::isinf(dt)) ? dt : 0.0;
  hitch_ = dt_ > kHitchS;
  acc_ += dt_;
  // Small epsilon so 2 x (1/120) counts as one 1/60 step despite rounding (as FixedClock).
  const double due = std::floor(acc_ / step_ + 1e-9);
  wanted_ = static_cast<int>(std::min(due, double(kMaxSteps)));
  return wanted_;
}

bool SimPacer::may_step(int ran, double spent_s) const {
  if (ran >= wanted_) return false;
  if (ran == 0) return true;  // progress every frame, even when one step alone is over budget
  // The next step is predicted to cost the mean of this frame's steps so far.
  return spent_s + spent_s / double(ran) <= budget_s_;
}

bool SimPacer::end_frame(int ran) {
  ran = std::clamp(ran, 0, wanted_);
  acc_ = std::max(0.0, acc_ - double(ran) * step_);
  const double frac = acc_ - std::floor(acc_ / step_ + 1e-9) * step_;
  // Keep at most one step of backlog (+ the fraction) for the next frame; drop the rest.
  // A hitch drops everything but the fraction (the FixedClock rule).
  const double keep = hitch_ ? std::max(0.0, frac) : std::min(acc_, step_ + std::max(0.0, frac));
  const double dropped = acc_ - keep;
  acc_ = keep;
  if (hitch_ || dt_ <= 0.0) return false;

  const double sim = double(ran) * step_;
  window_.push_back({dt_, sim});
  win_real_ += dt_;
  win_sim_ += sim;
  while (window_.size() > 1 && win_real_ - window_.front().real_s >= kWindowS) {
    win_real_ -= window_.front().real_s;
    win_sim_ -= window_.front().sim_s;
    window_.pop_front();
  }
  const bool drop = dropped > 1e-9;
  since_drop_s_ = drop ? 0.0 : since_drop_s_ + dt_;
  bool started = false;
  if (!slowed_ && drop && win_real_ >= kWindowS * 0.999 && window_ratio() < kSlowRatio) {
    slowed_ = true;
    started = true;
  } else if (slowed_ && since_drop_s_ >= kClearAfterS) {
    slowed_ = false;
  }
  ++totals_.frames;
  totals_.slowed_frames += slowed_ ? 1u : 0u;
  totals_.steps += static_cast<std::uint64_t>(ran);
  totals_.real_s += dt_;
  totals_.sim_s += sim;
  totals_.dropped_s += dropped;
  return started;
}

double SimPacer::window_ratio() const { return win_real_ > 0.0 ? std::min(1.0, win_sim_ / win_real_) : 1.0; }

}  // namespace d3
