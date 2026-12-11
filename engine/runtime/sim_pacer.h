// Kinex (D3 Engine) — paces the fixed simulation steps of `kinex run` against the frame:
// smooth frames first, the simulation slows down instead.
//
// Every rendered frame the steps that are due (real time / fixed dt, as FixedClock) run until
// their wall time would pass the frame's step budget (sim_step_budget_s: a share of the frame
// interval). The steps that did not fit are dropped, except at most one step of backlog that is
// carried to the next frame (so a frame that happens to want 2 steps does not lose one when the
// average keeps up). Dropped time means the simulation runs slower than real time; the steps
// themselves stay fixed dt, so the simulation is exactly as deterministic as before. At least one
// due step runs per frame, so a step that alone is longer than the budget still makes progress.
//
// Slowdown detection with hysteresis: slowed() turns on when, over the last kWindowS of real time,
// less than kSlowRatio of the wanted simulation time ran; it turns off after kClearAfterS of real
// time in which no frame dropped time. Frames with a hitch (dt > kHitchS: window dragged, debugger)
// are not counted (their backlog is dropped as FixedClock does).
//
// Pure logic, no clock of its own: the caller measures time, so tests drive it with numbers.
#pragma once

#include <cstdint>
#include <deque>

namespace d3 {

// Wall-time budget for the fixed steps of one frame: kSimBudgetShare of the frame interval
// (1 / target fps). The rest of the frame is left for scripts' frame work, building the frame and
// presenting. 0.65 at 60 FPS = 10.8 ms; at 30 FPS = 21.7 ms; at 120 FPS = 5.4 ms.
inline constexpr double kSimBudgetShare = 0.65;
double sim_step_budget_s(double target_fps);

class SimPacer {
 public:
  static constexpr int kMaxSteps = 8;            // steps per frame at most (as FixedClock)
  static constexpr double kWindowS = 0.5;        // slowdown is judged over this much real time
  static constexpr double kSlowRatio = 0.9;      // slowed when less than this share of sim time ran
  static constexpr double kClearAfterS = 1.0;    // back to normal after this long without drops
  static constexpr double kHitchS = 0.25;        // a longer frame is a hitch, not load

  SimPacer(double hz, double budget_s);

  // Start of a frame: feed the real elapsed time (s); returns the steps that are due now.
  int begin_frame(double dt);
  // Before running step number `ran` (0-based) of this frame: true if it may run, given the wall
  // time (s) the `ran` steps before it took this frame. The first due step always runs.
  bool may_step(int ran, double spent_s) const;
  // End of a frame: `ran` steps were run. Drops what did not fit and updates the detector.
  // Returns true when slowed() turned on in this frame (log it once).
  bool end_frame(int ran);

  bool slowed() const { return slowed_; }
  // Simulation time run / real time over the detector window (1 = full speed).
  double window_ratio() const;
  double budget_s() const { return budget_s_; }
  double step() const { return step_; }
  // Accumulated time not yet stepped (s), at most about one step + a fraction after end_frame.
  double backlog_s() const { return acc_; }

  // Whole-run totals for `kinex run --report` (hitch frames excluded).
  struct Totals {
    std::uint64_t frames = 0, slowed_frames = 0, steps = 0;
    double real_s = 0, sim_s = 0, dropped_s = 0;
    double speed() const { return real_s > 0 ? sim_s / real_s : 1.0; }  // effective sim speed
    double slowed_share() const { return frames ? double(slowed_frames) / double(frames) : 0.0; }
  };
  const Totals& totals() const { return totals_; }

 private:
  double step_;
  double budget_s_;
  double acc_ = 0.0;
  double dt_ = 0.0;
  int wanted_ = 0;
  bool hitch_ = false;
  bool slowed_ = false;
  double since_drop_s_ = 0.0;
  struct Sample {
    double real_s, sim_s;
  };
  std::deque<Sample> window_;
  double win_real_ = 0.0, win_sim_ = 0.0;
  Totals totals_;
};

}  // namespace d3
