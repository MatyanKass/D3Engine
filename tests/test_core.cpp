#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "core/clock.h"
#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "core/rng.h"
#include "runtime/sim_pacer.h"

TEST_CASE("rng_same_seed_same_sequence") {
  d3::Rng a(12345), b(12345), c(12346);
  bool any_diff = false;
  for (int i = 0; i < 1000; ++i) {
    const auto x = a.next_u32();
    CHECK(x == b.next_u32());
    if (x != c.next_u32()) any_diff = true;
  }
  CHECK(any_diff);
  for (int i = 0; i < 1000; ++i) {
    const float f = a.next_float();
    CHECK(f >= 0.0f);
    CHECK(f < 1.0f);
  }
  // Golden values: lock the generator so a silent change breaks replays.
  d3::Rng g(42);
  const uint32_t first[4] = {g.next_u32(), g.next_u32(), g.next_u32(), g.next_u32()};
  CHECK(first[0] == 3270867926u);
  CHECK(first[1] == 1795671209u);
  CHECK(first[2] == 1924641435u);
  CHECK(first[3] == 1143034755u);
}

TEST_CASE("detmath_matches_reference_table") {
  struct Row { double x, s, c; };
  // Reference values (correctly rounded, from high-precision math).
  const Row table[] = {
      {0.0, 0.0, 1.0},
      {0.5, 0.479425538604203, 0.8775825618903728},
      {1.0, 0.8414709848078965, 0.5403023058681398},
      {2.0, 0.9092974268256817, -0.4161468365471424},
      {-1.0, -0.8414709848078965, 0.5403023058681398},
      {3.141592653589793, 1.2246467991473532e-16, -1.0},
      {10.0, -0.5440211108893698, -0.8390715290764524},
      {100.0, -0.5063656411097588, 0.8623188722876839},
      {1e-9, 1e-9, 1.0},
  };
  for (const Row& r : table) {
    CAPTURE(r.x);
    CHECK(std::abs(d3::detmath::sin(r.x) - r.s) <= 2e-16 * (1.0 + std::abs(r.s)));
    CHECK(std::abs(d3::detmath::cos(r.x) - r.c) <= 2e-16 * (1.0 + std::abs(r.c)));
  }
  CHECK(d3::detmath::sqrt(2.0) == 1.4142135623730951);
  CHECK(d3::detmath::sqrt(0.25) == 0.5);
  CHECK(std::isnan(d3::detmath::sin(INFINITY)));
  CHECK(std::isnan(d3::detmath::cos(NAN)));
  // Sweep: stays close to the platform libm on a wide range (sanity, not determinism).
  for (int i = -2000; i <= 2000; ++i) {
    const double x = i * 0.0137;
    CHECK(std::abs(d3::detmath::sin(x) - std::sin(x)) < 4e-16);
    CHECK(std::abs(d3::detmath::cos(x) - std::cos(x)) < 4e-16);
  }
}

TEST_CASE("fixed_clock_accumulates") {
  d3::FixedClock clk(60.0);
  CHECK(clk.step() == doctest::Approx(1.0 / 60.0));
  int total = 0;
  for (int i = 0; i < 10; ++i) total += clk.steps_for(1.0 / 120.0);
  CHECK(total == 5);
  CHECK(clk.steps_for(1.0 / 30.0) == 2);
  CHECK(clk.steps_for(0.0) == 0);
  CHECK(clk.steps_for(-1.0) == 0);
  // A huge hitch is capped (no spiral of death) and the backlog is dropped.
  CHECK(clk.steps_for(10.0) == clk.max_steps());
  CHECK(clk.steps_for(0.0) == 0);
  CHECK(clk.total_steps() == 7u + static_cast<uint64_t>(clk.max_steps()));
  CHECK(clk.alpha() >= 0.0);
  CHECK(clk.alpha() < 1.0);
}

namespace {

// Drives a SimPacer like `kinex run`: every step costs `cost_s` of wall time; a frame's real
// length is max(frame interval, the stepping time + 1 ms of other work). Returns the steps run.
struct PacerRun {
  d3::SimPacer pacer{60.0, d3::sim_step_budget_s(60.0)};
  double now = 0.0;
  int started = 0, cleared = 0;
  double last_len = 1.0 / 60.0;  // real length of the previous frame
  int frame(double interval, double cost_s) {
    const bool was = pacer.slowed();
    pacer.begin_frame(last_len);
    int ran = 0;
    while (pacer.may_step(ran, ran * cost_s)) ++ran;
    started += pacer.end_frame(ran) ? 1 : 0;
    cleared += (was && !pacer.slowed()) ? 1 : 0;
    last_len = std::max(interval, ran * cost_s + 0.001);
    now += last_len;
    return ran;
  }
};

}  // namespace

TEST_CASE("sim_pacer_budget_is_a_share_of_the_frame") {
  CHECK(d3::sim_step_budget_s(60.0) == doctest::Approx(0.65 / 60.0));
  CHECK(d3::sim_step_budget_s(30.0) == doctest::Approx(0.65 / 30.0));
  CHECK(d3::sim_step_budget_s(0.0) == doctest::Approx(0.65 / 60.0));  // unknown -> 60 FPS
}

TEST_CASE("sim_pacer_keeps_full_speed_when_steps_fit") {
  PacerRun r;
  int steps = 0;
  for (int i = 0; i < 600; ++i) steps += r.frame(1.0 / 60.0, 0.002);
  CHECK(std::abs(steps - 600) <= 1);
  CHECK_FALSE(r.pacer.slowed());
  CHECK(r.started == 0);
  CHECK(r.pacer.totals().dropped_s == doctest::Approx(0.0));
  CHECK(r.pacer.totals().speed() == doctest::Approx(1.0).epsilon(0.01));
  CHECK(r.pacer.totals().slowed_share() == 0.0);
}

TEST_CASE("sim_pacer_jitter_carries_one_step_instead_of_dropping") {
  // Frames alternate 0.2 and 1.8 intervals (every other one wants 2 steps); 2 steps of 7 ms do not fit the
  // 10.8 ms budget, but the average keeps up: the carried step runs next frame, nothing is lost.
  d3::SimPacer p(60.0, d3::sim_step_budget_s(60.0));
  int steps = 0;
  for (int i = 0; i < 600; ++i) {
    p.begin_frame((i % 2 ? 1.8 : 0.2) / 60.0);
    int ran = 0;
    while (p.may_step(ran, ran * 0.007)) ++ran;
    CHECK(ran <= 1);
    p.end_frame(ran);
    steps += ran;
  }
  CHECK(std::abs(steps - 600) <= 1);
  CHECK(p.totals().dropped_s == doctest::Approx(0.0));
  CHECK_FALSE(p.slowed());
}

TEST_CASE("sim_pacer_slows_down_with_hysteresis") {
  PacerRun r;
  for (int i = 0; i < 60; ++i) r.frame(1.0 / 60.0, 0.001);  // 1 s at full speed
  CHECK_FALSE(r.pacer.slowed());
  // Heavy steps (30 ms each): one step per frame, ~32 ms frames -> ~half speed, never several
  // steps in one frame (no stutter: the frame length stays the same).
  const double t0 = r.now;
  double on_at = -1.0;
  for (int i = 0; i < 90; ++i) {
    CHECK(r.frame(1.0 / 60.0, 0.030) == 1);
    if (on_at < 0 && r.pacer.slowed()) on_at = r.now - t0;
  }
  CHECK(r.pacer.slowed());
  CHECK(r.started == 1);  // logged once
  CHECK(on_at > 0.0);
  CHECK(on_at < 0.6);  // within about the 0.5 s window
  CHECK(r.pacer.window_ratio() == doctest::Approx(0.53).epsilon(0.1));
  CHECK(r.pacer.window_ratio() < d3::SimPacer::kSlowRatio);
  // Back to light steps: stays "slowed" for kClearAfterS, then clears once.
  const double t1 = r.now;
  double off_at = -1.0;
  for (int i = 0; i < 120; ++i) {
    r.frame(1.0 / 60.0, 0.001);
    if (off_at < 0 && !r.pacer.slowed()) off_at = r.now - t1;
  }
  CHECK_FALSE(r.pacer.slowed());
  CHECK(r.cleared == 1);
  CHECK(off_at >= d3::SimPacer::kClearAfterS - 0.02);
  CHECK(off_at < d3::SimPacer::kClearAfterS + 0.1);
  // Alternating heavy/light bursts shorter than the window do not flicker the state.
  const int started = r.started;
  for (int k = 0; k < 10; ++k) {
    for (int i = 0; i < 4; ++i) r.frame(1.0 / 60.0, 0.030);
    for (int i = 0; i < 20; ++i) r.frame(1.0 / 60.0, 0.001);
  }
  CHECK(r.started - started <= 1);
  CHECK(r.cleared <= 2);
  const d3::SimPacer::Totals& t = r.pacer.totals();
  CHECK(t.slowed_frames > 0);
  CHECK(t.speed() < 1.0);
  CHECK(t.dropped_s > 0.5);
  CHECK(t.sim_s == doctest::Approx(double(t.steps) / 60.0));
}

TEST_CASE("sim_pacer_hitch_is_not_a_slowdown") {
  d3::SimPacer p(60.0, d3::sim_step_budget_s(60.0));
  for (int i = 0; i < 60; ++i) {
    p.begin_frame(1.0 / 60.0);
    p.end_frame(1);
  }
  CHECK(p.begin_frame(3.0) == d3::SimPacer::kMaxSteps);  // capped like FixedClock
  CHECK_FALSE(p.end_frame(2));
  CHECK(p.backlog_s() < p.step());  // the hitch's backlog is dropped
  CHECK_FALSE(p.slowed());
  CHECK(p.totals().frames == 60u);  // the hitch frame is not counted
}

TEST_CASE("hash64_fnv1a_known_values") {
  CHECK(d3::hash64("", 0) == 0xcbf29ce484222325ull);
  CHECK(d3::hash64("a", 1) == 0xaf63dc4c8601ec8cull);
  CHECK(d3::hash64(std::string_view("foobar")) == 0x85944171f73967e8ull);
}

TEST_CASE("log_keeps_recent_lines") {
  d3::Log::clear_recent();
  std::vector<std::string> seen;
  d3::Log::set_sink([&](d3::LogLevel, std::string_view m) { seen.emplace_back(m); });
  d3::Log::info("hello {}", 42);
  d3::Log::warn("w {}", "x");
  d3::Log::error("e");
  d3::Log::set_sink(nullptr);
  REQUIRE(seen.size() == 3);
  CHECK(seen[0] == "hello 42");
  const auto recent = d3::Log::recent(10);
  REQUIRE(recent.size() == 3);
  CHECK(recent[0].find("[info] hello 42") != std::string::npos);
  CHECK(recent[2].find("[error] e") != std::string::npos);
}
