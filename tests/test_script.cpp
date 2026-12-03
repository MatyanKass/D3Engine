#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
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
