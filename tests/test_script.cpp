#include <doctest/doctest.h>

#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/detmath.h"
#include "core/log.h"
#include "core/rng.h"
#include "scene/scene.h"
#include "script/luau_vm.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_script_" + std::to_string(rng.next_u32()));
    fs::create_directories(path / "scripts");
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  void write(const std::string& rel, const std::string& text) const {
    fs::create_directories((path / rel).parent_path());
    std::ofstream(path / rel, std::ios::binary) << text;
  }
};

struct Session {
  TempDir dir;
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Context ctx;
  LuauVM vm;
  Session() {
    register_builtin_commands(reg);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.fs_root = dir.path;
    journal.bind(ctx);
    vm.bind(&ctx, dir.path);
  }
  // Runs source as entity 1's script; returns true if it ran without error.
  bool run(const std::string& src) { return vm.run_string(1, "Thing", "scripts/test.luau", src); }
  std::string last_error() const { return vm.errors().empty() ? "" : vm.errors().back().text(); }
};

}  // namespace

TEST_CASE("luau_sandbox_no_io") {
  Session s;
  // Nothing that reaches files, processes or code loading exists.
  CHECK(s.run(R"(
    assert(io == nil, "io")
    assert(os == nil, "os")
    assert(debug == nil, "debug")
    assert(loadstring == nil, "loadstring")
    assert(load == nil and dofile == nil and loadfile == nil, "load*")
    assert(getfenv == nil and setfenv == nil, "fenv")
    assert(collectgarbage == nil, "collectgarbage")
  )"));
  // Globals and library tables are read-only for scripts.
  CHECK(!s.run("string.rep = nil"));
  CHECK(!s.run("math.huge = 1"));
  // Writing a global stays in the script's own environment.
  CHECK(s.run("x_global = 5"));
  CHECK(s.run("assert(x_global == nil)"));

  // require: only files inside the project folder.
  s.dir.write("scripts/util.luau", "return { answer = 42 }");
  CHECK(s.run(R"(assert(require("scripts/util").answer == 42))"));
  CHECK(!s.run(R"(require("../../Windows/win"))"));
  CHECK(s.last_error().find("outside") != std::string::npos);
  CHECK(!s.run(R"(require("C:/Windows/System32/drivers/etc/hosts"))"));
  CHECK(!s.run(R"(require("scripts/missing"))"));
  // A module that failed can be required again after it is fixed.
  s.dir.write("scripts/flaky.luau", "error('not yet')");
  CHECK(!s.run(R"(require("scripts/flaky"))"));
  CHECK(s.last_error().find("not yet") != std::string::npos);
  s.dir.write("scripts/flaky.luau", "return 7");
  CHECK(s.run(R"(assert(require("scripts/flaky") == 7))"));

  // project.* would replace the running world: not callable from scripts.
  CHECK(!s.run(R"(kinex.call("project.create", {path = "x"}))"));
  CHECK(s.last_error().find("NotAllowedFromScript") != std::string::npos);
  CHECK(!fs::exists(s.dir.path / "x"));
}

TEST_CASE("luau_kinex_call_from_registry") {
  Session s;
  CHECK(s.run(R"(
    local r = kinex.call("scene.create_entity", {name = "Crate", components = {Transform2D = {pos = {1.5, 2}}}})
    assert(r.id == 1, "id")
    local same = kinex.scene.get({id = r.id})
    assert(same.entity.name == "Crate")
    assert(same.entity.world.pos[1] == 1.5)
    local names = kinex.commands()
    assert(table.find(names, "physics.raycast") ~= nil)
  )"));
  REQUIRE(s.scene.find(1));
  CHECK(s.scene.find(1)->transform->pos.x == doctest::Approx(1.5f));
  // Journaled with author "script".
  REQUIRE(!s.journal.entries().empty());
  CHECK(s.journal.entries().front().author == Author::Script);

  // Command errors raise a Luau error with the code.
  CHECK(!s.run(R"(kinex.scene.get({id = 999}))"));
  CHECK(s.last_error().find("NotFound") != std::string::npos);
  CHECK(!s.run(R"(kinex.call("no.such_command"))"));
  CHECK(s.last_error().find("UnknownCommand") != std::string::npos);
  // Unsupported values are rejected, not crashed on.
  CHECK(!s.run(R"(kinex.scene.get({id = function() end}))"));
  CHECK(!s.run(R"(local t = {} t.self = t kinex.scene.get(t))"));
}

TEST_CASE("luau_errors_report_file_line_and_entity") {
  Session s;
  CHECK(!s.vm.run_string(7, "Door", "scripts/door.luau", "local a = 1\nlocal b = 2\nerror('door is stuck')\n"));
  REQUIRE(!s.vm.errors().empty());
  const ScriptError& e = s.vm.errors().back();
  CHECK(e.file == "scripts/door.luau");
  CHECK(e.line == 3);
  CHECK(e.entity == 7);
  CHECK(e.text() == "scripts/door.luau:3: door is stuck (entity 7 'Door')");

  // Compile errors too.
  CHECK(!s.vm.run_string(8, "Bad", "scripts/bad.luau", "local x = = 1"));
  CHECK(s.vm.errors().back().file == "scripts/bad.luau");
  CHECK(s.vm.errors().back().line == 1);
  CHECK(s.vm.errors().back().entity == 8);

  // Errors inside event handlers carry the entity of the script that connected them.
  CHECK(s.vm.run_string(9, "Clock", "scripts/clock.luau",
                        "kinex.Heartbeat:Connect(function(dt)\n  error('tick ' .. dt)\nend)\n"));
  s.vm.heartbeat(0.5);
  CHECK(s.vm.errors().back().text() == "scripts/clock.luau:2: tick 0.5 (entity 9 'Clock')");
}

TEST_CASE("luau_events_heartbeat_and_touched") {
  Session s;
  CHECK(s.vm.run_string(3, "Box", "scripts/box.luau", R"(
    total = 0
    hits = {}
    kinex.Heartbeat:Connect(function(dt) total += dt end)
    script.Touched:Connect(function(other, sensor) table.insert(hits, other) end)
    local c = kinex.Heartbeat:Connect(function() error("disconnected handler ran") end)
    c.Disconnect()
    kinex.Heartbeat:Connect(function()
      if total >= 1 then
        kinex.scene.create_entity({name = "after " .. #hits .. " hits"})
      end
    end)
  )"));
  s.vm.touched(3, 11, false);
  s.vm.touched(12, 3, true);
  s.vm.touched(20, 21, false);  // not ours
  for (int i = 0; i < 60; ++i) s.vm.heartbeat(1.0 / 60.0);
  CHECK(s.vm.errors().empty());
  REQUIRE(s.scene.size() >= 1);
  CHECK(s.scene.find(1)->name == "after 2 hits");
}

TEST_CASE("luau_runaway_script_is_stopped") {
  Session s;
  s.vm.set_time_budget_ms(50);
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!s.run("while true do end"));
  CHECK(s.last_error().find("time budget") != std::string::npos);
  MESSAGE("plain loop stopped");
  // pcall cannot swallow the budget forever.
  CHECK(!s.run("while true do pcall(function() while true do end end) end"));
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  CHECK(secs < 5.0);
  // print goes to the log, not stdout (stdout is the MCP channel).
  CHECK(s.run("print('hello from a script')"));
}

// ---- review fixes ------------------------------------------------------------------

namespace {

std::uint64_t bits(double d) {
  std::uint64_t u = 0;
  std::memcpy(&u, &d, sizeof u);
  return u;
}

// Distance in units of the last place of the reference.
double ulps(double got, double want) {
  if (got == want || (std::isnan(got) && std::isnan(want))) return 0.0;
  if (std::isnan(got) || std::isnan(want) || std::isinf(got) || std::isinf(want)) return 1e30;
  const double u = std::nextafter(std::fabs(want), std::numeric_limits<double>::infinity()) - std::fabs(want);
  return std::fabs(got - want) / u;
}

}  // namespace

// The new detmath functions: recorded bit patterns (the same on every platform and
// compiler, that is the point) and closeness to the system libm.
TEST_CASE("detmath_transcendentals_recorded_bits") {
  const struct {
    const char* what;
    double got;
    std::uint64_t want;
  } table[] = {
      {"tan(0.5)", detmath::tan(0.5), 0x3fe17b4f5bf3474aull},
      {"tan(1.3)", detmath::tan(1.3), 0x400cd11b1696e97full},
      {"tan(-2.75)", detmath::tan(-2.75), 0x3fda6d3f2d2fbddfull},
      {"tan(100.0)", detmath::tan(100.0), 0xbfe2ca74d62b5d37ull},
      {"tan(1e6)", detmath::tan(1e6), 0xbfd7e9768ab734c0ull},
      {"tan(1e22)", detmath::tan(1e22), 0x3ffcc82eb6786a55ull},
      {"atan(0.3)", detmath::atan(0.3), 0x3fd2a73a661eaf06ull},
      {"atan(0.6)", detmath::atan(0.6), 0x3fe14b1dd5f90ce1ull},
      {"atan(1.0)", detmath::atan(1.0), 0x3fe921fb54442d18ull},
      {"atan(2.0)", detmath::atan(2.0), 0x3ff1b6e192ebbe44ull},
      {"atan(-37.5)", detmath::atan(-37.5), 0xbff8b4c7ed7e4639ull},
      {"atan(1e20)", detmath::atan(1e20), 0x3ff921fb54442d18ull},
      {"atan2(1.0, 1.0)", detmath::atan2(1.0, 1.0), 0x3fe921fb54442d18ull},
      {"atan2(-3.0, 4.0)", detmath::atan2(-3.0, 4.0), 0xbfe4978fa3269ee1ull},
      {"atan2(2.5, -0.1)", detmath::atan2(2.5, -0.1), 0x3ff9c5bc055fe183ull},
      {"atan2(-1e-9, -7.0)", detmath::atan2(-1e-9, -7.0), 0xc00921fb543f4483ull},
      {"atan2(0.0, -1.0)", detmath::atan2(0.0, -1.0), 0x400921fb54442d18ull},
      {"asin(0.25)", detmath::asin(0.25), 0x3fd02be9ce0b87cdull},
      {"asin(-0.999)", detmath::asin(-0.999), 0xbff86ac9ad18f803ull},
      {"acos(0.25)", detmath::acos(0.25), 0x3ff51700e0c14b25ull},
      {"acos(-0.7)", detmath::acos(-0.7), 0x4002c501446cd5f2ull},
      {"acos(1.0)", detmath::acos(1.0), 0x0000000000000000ull},
      {"exp(1.0)", detmath::exp(1.0), 0x4005bf0a8b14576aull},
      {"exp(-0.3)", detmath::exp(-0.3), 0x3fe7b4c869c37c05ull},
      {"exp(10.5)", detmath::exp(10.5), 0x40e1bb7015e84d3bull},
      {"exp(-700.0)", detmath::exp(-700.0), 0x00d14f2b0fb9307full},
      {"exp(709.0)", detmath::exp(709.0), 0x7fdd422d2be5dc9bull},
      {"exp(1e-10)", detmath::exp(1e-10), 0x3ff000000006df38ull},
      {"log(2.0)", detmath::log(2.0), 0x3fe62e42fefa39efull},
      {"log(0.1)", detmath::log(0.1), 0xc0026bb1bbb55515ull},
      {"log(123456.789)", detmath::log(123456.789), 0x40277281cad8a844ull},
      {"log(1e-310)", detmath::log(1e-310), 0xc0864e69394d9508ull},
      {"log(1.0000001)", detmath::log(1.0000001), 0x3e7ad7f2847b6492ull},
      {"log10(1000.0)", detmath::log10(1000.0), 0x4008000000000000ull},
      {"log10(0.3)", detmath::log10(0.3), 0xbfe0bb6c34d81502ull},
      {"log2(8.0)", detmath::log2(8.0), 0x4008000000000000ull},
      {"log2(10.0)", detmath::log2(10.0), 0x400a934f0979a371ull},
      {"log2(0.7)", detmath::log2(0.7), 0xbfe0776228967d14ull},
      {"pow(2.0, 0.5)", detmath::pow(2.0, 0.5), 0x3ff6a09e667f3bcdull},
      {"pow(10.0, -3.0)", detmath::pow(10.0, -3.0), 0x3f50624dd2f1a9fcull},
      {"pow(1.5, 37.25)", detmath::pow(1.5, 37.25), 0x414ba99172254fa8ull},
      {"pow(-2.0, 5.0)", detmath::pow(-2.0, 5.0), 0xc040000000000000ull},
      {"pow(0.3, 0.3)", detmath::pow(0.3, 0.3), 0x3fe64c8e84c5f4e9ull},
      {"pow(7.0, 100.0)", detmath::pow(7.0, 100.0), 0x517aa3b2c5319d5eull},
      {"pow(1e-200, 1.7)", detmath::pow(1e-200, 1.7), 0x0000000000000000ull},
      {"sin(1e22)", detmath::sin(1e22), 0x3febf809b25497f6ull},
      {"cos(-1e15)", detmath::cos(-1e15), 0xbfe17ae632761c3aull},
      {"sin(3e9)", detmath::sin(3e9), 0x3fef958b3b760a12ull},
  };
  for (const auto& row : table) {
    CAPTURE(row.what);
    CHECK(bits(row.got) == row.want);
  }
  // Exact cases.
  CHECK(detmath::pow(2.0, 10.0) == 1024.0);
  CHECK(detmath::pow(-8.0, 1.0 / 3.0) != detmath::pow(-8.0, 1.0 / 3.0));  // NaN, like pow
  CHECK(detmath::log2(1024.0) == 10.0);
  CHECK(detmath::log2(0.125) == -3.0);
  CHECK(detmath::log10(1000.0) == doctest::Approx(3.0).epsilon(1e-15));
  CHECK(detmath::exp(0.0) == 1.0);
  CHECK(detmath::log(1.0) == 0.0);
  CHECK(detmath::atan2(0.0, 1.0) == 0.0);
  CHECK(std::isinf(detmath::exp(710.0)));
  CHECK(detmath::exp(-800.0) == 0.0);
  CHECK(std::isinf(detmath::log(0.0)));
  CHECK(std::isnan(detmath::log(-1.0)));
  CHECK(std::isnan(detmath::asin(1.5)));
  CHECK(std::isnan(detmath::tan(std::numeric_limits<double>::infinity())));
  CHECK(std::isfinite(detmath::tan(1e300)));  // huge arguments: rough but defined
  CHECK(std::isfinite(detmath::sin(1e300)));
}

TEST_CASE("detmath_transcendentals_close_to_libm") {
  Rng rng(20261208);
  auto uni = [&](double lo, double hi) { return lo + (hi - lo) * (double(rng.next_u32()) / 4294967296.0); };
  double worst = 0.0;
  for (int i = 0; i < 20000; ++i) {
    const double x = uni(-50, 50), y = uni(-50, 50), p = uni(1e-6, 100), q = uni(-1, 1), e = uni(-700, 700);
    const double errs[] = {ulps(detmath::tan(x), std::tan(x)),         ulps(detmath::atan(x), std::atan(x)),
                           ulps(detmath::atan2(y, x), std::atan2(y, x)), ulps(detmath::asin(q), std::asin(q)),
                           ulps(detmath::acos(q), std::acos(q)),       ulps(detmath::exp(e), std::exp(e)),
                           ulps(detmath::log(p), std::log(p)),         ulps(detmath::log10(p), std::log10(p)),
                           ulps(detmath::log2(p), std::log2(p)),       ulps(detmath::pow(p, y), std::pow(p, y))};
    for (double err : errs) worst = std::max(worst, err);
  }
  CAPTURE(worst);
  CHECK(worst <= 4.0);  // measured 2; libm itself is allowed about 1
}

// Scripts get the engine's math, not the system libm: bit-equal to d3::detmath,
// also through a local alias, in a handler and in a required module.
TEST_CASE("luau_math_uses_deterministic_functions") {
  Session s;
  s.dir.write("scripts/m.luau", "return { s = math.sin(1e22), p = math.pow(1.5, 37.25) }");
  const double want[] = {detmath::sin(1e22),        detmath::sin(1e22),       detmath::sin(1e22),
                         detmath::cos(-1e15),       detmath::tan(1.3),        detmath::asin(0.25),
                         detmath::acos(-0.7),       detmath::atan(2.0),       detmath::atan2(-3.0, 4.0),
                         detmath::exp(10.5),        detmath::log(123456.789), detmath::log10(0.3),
                         detmath::log2(10.0),       detmath::log10(0.3),      detmath::log(5.0) / detmath::log(3.0),
                         detmath::pow(1.5, 37.25),  detmath::pow(1.5, 37.25), std::sqrt(2.0),
                         detmath::sin(1e22)};
  // The expected doubles go into the script as 17-digit literals (exact round trip).
  std::string src = "local want = {";
  for (double w : want) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", w);
    src += std::string(buf) + ",";
  }
  src += R"(}
    local sin = math.sin
    local m = require("scripts/m")
    local got = {
      math.sin(1e22), sin(1e22), m.s, math.cos(-1e15), math.tan(1.3), math.asin(0.25),
      math.acos(-0.7), math.atan(2.0), math.atan2(-3.0, 4.0), math.exp(10.5), math.log(123456.789), math.log10(0.3),
      math.log(10.0, 2), math.log(0.3, 10), math.log(5.0, 3.0), math.pow(1.5, 37.25), m.p, math.sqrt(2.0),
    }
    local function check()
      got[#want] = math.sin(1e22)  -- inside a handler too
      for i = 1, #want do
        if got[i] ~= want[i] then error("math value " .. i .. " differs: " .. tostring(got[i]) .. " vs " .. want[i]) end
      end
    end
    check()
    kinex.Heartbeat:Connect(check)
    -- the rest of math still works and the table is still read-only
    assert(math.floor(2.5) == 2 and math.abs(-3) == 3 and math.max(1, 2) == 2 and math.pi > 3.14)
    assert(math.sinh(0) == 0 and math.cosh(0) == 1 and math.tanh(100) == 1 and math.tanh(-100) == -1)
    assert(math.abs(math.sinh(3.0) - 10.017874927409903) < 1e-13)
    assert(math.abs(math.sinh(0.01) - 0.010000166667500002) < 1e-17)
    assert(math.abs(math.cosh(3.0) - 10.067661995777765) < 1e-13)
    assert(not pcall(function() math.sin = nil end))
  )";
  CHECK(s.vm.run_string(3, "Check", "scripts/check.luau", src));
  s.vm.heartbeat(1.0 / 60.0);
  CHECK(s.last_error() == "");
  // The system sine differs from the engine's at this argument on common libms; where it
  // does, the equality above proves the script did not get the libm one.
  if (std::sin(1e22) == detmath::sin(1e22)) MESSAGE("libm sin(1e22) equals detmath here; the check is weaker");
}

// What a script can push into the process outside its own (capped) heap is bounded.
TEST_CASE("luau_script_cannot_grow_process_memory") {
  Session s;
  // 1. Errors: a script failing every step keeps only the newest kMaxErrors, counted in total.
  REQUIRE(s.run("local n = 0 kinex.Heartbeat:Connect(function() n += 1 error('fail ' .. n) end)"));
  Log::set_sink([](LogLevel, std::string_view) {});  // keep the test output short
  for (int i = 0; i < 1000; ++i) s.vm.heartbeat(1.0 / 60.0);
  Log::set_sink(nullptr);
  CHECK(s.vm.errors().size() == LuauVM::kMaxErrors);
  CHECK(s.vm.errors_total() == 1000);
  CHECK(s.vm.errors().back().message == "fail 1000");
  CHECK(s.vm.errors().front().message == "fail " + std::to_string(1000 - LuauVM::kMaxErrors + 1));
  // One huge message is cut.
  Log::set_sink([](LogLevel, std::string_view) {});
  CHECK(!s.vm.run_string(5, "Loud", "scripts/loud.luau", "error(string.rep('x', 1000000))"));
  Log::set_sink(nullptr);
  CHECK(s.vm.errors().back().message.size() < 4096);
  CHECK(s.vm.errors().back().message.find("[truncated]") != std::string::npos);

  // 2. Tables handed to commands: too many values or too much text is refused before the copy.
  CHECK(!s.run(R"(
    local t = table.create(200000, 1)
    kinex.call("scene.create_entity", {name = "big", junk = t})
  )"));
  CHECK(s.last_error().find("too large") != std::string::npos);
  CHECK(!s.run(R"(
    local t = {}
    for i = 1, 100000 do t["k" .. i] = i end
    kinex.call("scene.create_entity", t)
  )"));
  CHECK(s.last_error().find("too large") != std::string::npos);
  CHECK(!s.run(R"(kinex.call("scene.create_entity", {name = string.rep("n", 5000000)}))"));
  CHECK(s.last_error().find("too large") != std::string::npos);
  // Wide but shallow nesting adds up too.
  CHECK(!s.run(R"(
    local row = table.create(300, 0)
    local t = table.create(300, row)
    kinex.call("scene.create_entity", {name = "grid", junk = t})
  )"));
  CHECK(s.last_error().find("too large") != std::string::npos);
  CHECK(s.scene.size() == 0);
  // Ordinary calls are untouched.
  CHECK(s.run(R"(kinex.call("scene.create_entity", {name = "ok", components = {Transform2D = {pos = {1, 2}}}}))"));
  CHECK(s.scene.size() == 1);

  // 3. print: one line of the log ring stays small.
  Log::clear_recent();
  Log::set_sink([](LogLevel, std::string_view) {});
  CHECK(s.run("print(string.rep('p', 3000000), string.rep('q', 3000000))"));
  Log::set_sink(nullptr);
  const auto lines = Log::recent(5);
  REQUIRE(!lines.empty());
  CHECK(lines.back().size() <= Log::kMaxLineBytes + 64);
  CHECK(lines.back().find("truncated") != std::string::npos);
  Log::clear_recent();
}

// A script can be taken out again; events keep entity id order whatever the load order.
TEST_CASE("luau_unload_script_and_entity_order") {
  Session s;
  auto add = [&](EntityId id) {
    return s.vm.run_string(id, "E" + std::to_string(id), "scripts/e.luau",
                           "kinex.Heartbeat:Connect(function() kinex.scene.create_entity({name = 'from " +
                               std::to_string(id) + "'}) end)\n"
                               "script.Touched:Connect(function() kinex.scene.create_entity({name = 'touch " +
                               std::to_string(id) + "'}) end)");
  };
  auto names = [&] {
    std::string all;
    for (const auto& [id, e] : s.scene.entities()) all += e.name + ";";
    return all;
  };
  REQUIRE(add(30));
  REQUIRE(add(10));  // loaded later, smaller id: must still fire first
  REQUIRE(add(20));
  CHECK(s.vm.script_count() == 3);
  s.vm.heartbeat(1.0 / 60.0);
  CHECK(names() == "from 10;from 20;from 30;");

  // Unloaded: no Heartbeat, no Touched, and it is gone from the count.
  CHECK(s.vm.has_script(20));
  CHECK(s.vm.unload_script(20) == 1);
  CHECK_FALSE(s.vm.has_script(20));
  CHECK(s.vm.unload_script(20) == 0);
  CHECK(s.vm.script_count() == 2);
  s.scene = Scene();
  s.vm.heartbeat(1.0 / 60.0);
  s.vm.touched(20, 10, false);
  CHECK(names() == "from 10;from 30;touch 10;");

  // Loaded again (an edited file): it runs from its new text, in id order.
  REQUIRE(s.vm.run_string(20, "E20", "scripts/e.luau",
                          "kinex.Heartbeat:Connect(function() kinex.scene.create_entity({name = 'new 20'}) end)"));
  s.scene = Scene();
  s.vm.heartbeat(1.0 / 60.0);
  CHECK(names() == "from 10;new 20;from 30;");
  CHECK(s.last_error() == "");
}

// require() remembers what it loaded: an edited or deleted module is noticed.
TEST_CASE("luau_changed_module_is_noticed") {
  Session s;
  s.dir.write("scripts/util.luau", "return { v = 1 }");
  s.dir.write("scripts/main.luau", "local u = require('scripts/util')\n"
                                   "kinex.scene.create_entity({name = 'v' .. u.v})");
  CHECK_FALSE(s.vm.modules_changed());  // nothing required yet
  REQUIRE(s.vm.load_script(1, "Main", "scripts/main.luau"));
  CHECK_FALSE(s.vm.modules_changed());
  s.dir.write("scripts/util.luau", "return { v = 2 }");
  CHECK(s.vm.modules_changed());
  // Reload: without clearing the cache the old module would be served.
  s.vm.unload_script(1);
  s.vm.clear_modules();
  REQUIRE(s.vm.load_script(1, "Main", "scripts/main.luau"));
  CHECK_FALSE(s.vm.modules_changed());
  REQUIRE(s.scene.size() == 2);
  CHECK(s.scene.find(1)->name == "v1");
  CHECK(s.scene.find(2)->name == "v2");
  fs::remove(s.dir.path / "scripts/util.luau");
  CHECK(s.vm.modules_changed());
}

// Time limits are counted (a cut makes the run machine-dependent) and an outer
// deadline overrides a generous per-call budget.
TEST_CASE("luau_budget_trips_are_counted_and_deadline_applies") {
  Session s;
  Log::set_sink([](LogLevel, std::string_view) {});
  s.vm.set_time_budget_ms(30);
  CHECK(s.vm.budget_trips() == 0);
  CHECK(s.run("local x = 0 for i = 1, 1000 do x += i end"));
  CHECK(s.vm.budget_trips() == 0);
  CHECK(!s.run("while true do end"));
  CHECK(s.vm.budget_trips() == 1);

  // A 60 s budget per call, but the batch may only take 50 ms more.
  s.vm.set_time_budget_ms(60000);
  REQUIRE(s.vm.run_string(2, "Slow", "scripts/slow.luau", "kinex.Heartbeat:Connect(function() while true do end end)"));
  s.vm.set_deadline_in_ms(50);
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 20; ++i) s.vm.heartbeat(1.0 / 60.0);  // after the deadline each one is cut at once
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  Log::set_sink(nullptr);
  CHECK(secs < 5.0);
  CHECK(s.vm.budget_trips() == 21);
  CHECK(s.last_error().find("time budget") != std::string::npos);
  s.vm.set_deadline_in_ms(-1);  // lifted again
  s.vm.unload_script(2);
  s.vm.set_time_budget_ms(1000);
  CHECK(s.run("local x = 0 for i = 1, 1000 do x += i end"));
  CHECK(s.vm.budget_trips() == 21);
}

TEST_CASE("required_module_does_not_see_the_requiring_script") {
  Session s;
  // The module is shared by every script that requires it: it must not capture the
  // environment (`script`, globals) of whichever script loaded it first.
  s.dir.write("scripts/who.luau", "return { id = script and script.Id or -1, leak = leaked_global }");
  CHECK(s.vm.run_string(7, "First", "scripts/a.luau", R"(
    leaked_global = "from first"
    local m = require("scripts/who")
    assert(m.id == -1, "module saw the requirer's script: " .. tostring(m.id))
    assert(m.leak == nil, "module saw the requirer's globals")
  )"));
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  // Engine API is still there for modules.
  s.dir.write("scripts/api.luau", "return { ok = type(kinex.call) == 'function' and math.sin(0) == 0 }");
  CHECK(s.run(R"(assert(require("scripts/api").ok))"));
}
