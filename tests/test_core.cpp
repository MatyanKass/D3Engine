#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "core/clock.h"
#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "core/rng.h"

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
