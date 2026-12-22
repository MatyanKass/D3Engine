// JavaScript scripting (QuickJS-ng): sandbox, API, errors, events, limits,
// determinism, and the shared event bus / ScriptHost. Mirrors test_script.cpp (Luau).
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/detmath.h"
#include "core/rng.h"
#include "scene/scene.h"
#include "script/js_vm.h"
#include "script/script_host.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()) ^
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)));
    path = fs::temp_directory_path() / ("kinex_js_" + std::to_string(rng.next_u32()));
    fs::create_directories(path / "scripts");
    path = fs::weakly_canonical(path);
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
  JsVM vm;
  Session() {
    register_builtin_commands(reg);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.fs_root = dir.path;
    journal.bind(ctx);
    vm.bind(&ctx, dir.path);
  }
  bool run(const std::string& src, const std::string& chunk = "scripts/test.js") {
    return vm.run_string(1, "Thing", chunk, src);
  }
  std::string last_error() const { return vm.errors().empty() ? "" : vm.errors().back().text(); }
};

}  // namespace

TEST_CASE("js_sandbox_no_io_no_eval") {
  Session s;
  CHECK(s.run(R"(
    for (const g of ['std', 'os', 'eval', 'setTimeout', 'setInterval', 'fetch', 'XMLHttpRequest', 'process',
                     'WeakRef', 'FinalizationRegistry', 'scriptArgs', 'bjson'])
      if (typeof globalThis[g] !== 'undefined') throw new Error('global ' + g + ' exists');
  )"));
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  // No code from strings, by any route.
  CHECK(!s.run("eval('1 + 1')"));
  CHECK(!s.run("new Function('return 1')()"));
  CHECK(s.last_error().find("EvalError") != std::string::npos);
  CHECK(!s.run("(function(){}).constructor('return 1')()"));
  CHECK(!s.run("(async function(){}).constructor('return 1')"));
  CHECK(!s.run("(function*(){}).constructor('yield 1')"));
  CHECK(!s.run("(async function*(){}).constructor('yield 1')"));
  CHECK(!s.run("Reflect.construct(Function, ['return 1'])"));
  CHECK(!s.run("globalThis['ev' + 'al']('1')"));
  // ... while the normal uses of Function still work.
  CHECK(s.run(R"(
    if (!((() => 1) instanceof Function)) throw new Error('instanceof');
    if (Math.max.apply(null, [1, 3, 2]) !== 3) throw new Error('apply');
    if (typeof Function.prototype.bind !== 'function') throw new Error('bind');
    class A { static make() { return new this(); } }
    if (!(A.make() instanceof A)) throw new Error('class');
  )"));
  CHECK_MESSAGE(s.vm.errors().size() == 8, s.last_error());

  // require: only files inside the project folder; relative to the requiring file.
  s.dir.write("scripts/util.js", "exports.answer = 42; exports.twice = require('./lib/twice').twice;");
  s.dir.write("scripts/lib/twice.js", "module.exports = { twice: (x) => 2 * x };");
  CHECK(s.run("if (require('scripts/util').answer !== 42 || require('./util.js').twice(4) !== 8) throw new Error('req')"));
  CHECK_MESSAGE(s.vm.errors().size() == 8, s.last_error());
  CHECK(!s.run("require('../../Windows/win')"));
  CHECK(s.last_error().find("outside") != std::string::npos);
  CHECK(!s.run("require('C:/Windows/System32/drivers/etc/hosts')"));
  CHECK(!s.run("require('scripts/missing')"));
  CHECK(!s.run("require('scripts/data.json')"));
  // A module that failed can be required again after it is fixed.
  s.dir.write("scripts/flaky.js", "throw new Error('not yet')");
  CHECK(!s.run("require('scripts/flaky')"));
  CHECK(s.last_error().find("not yet") != std::string::npos);
  s.dir.write("scripts/flaky.js", "module.exports = 7");
  CHECK(s.run("if (require('scripts/flaky') !== 7) throw new Error('retry')"));

  // project.* is not callable from scripts.
  CHECK(!s.run("kinex.call('project.create', {path: 'x'})"));
  CHECK(s.last_error().find("NotAllowedFromScript") != std::string::npos);
  CHECK(!fs::exists(s.dir.path / "x"));
}

TEST_CASE("js_es_modules_inside_the_project") {
  Session s;
  s.dir.write("scripts/vec.mjs", "export const add = (a, b) => [a[0] + b[0], a[1] + b[1]];\n");
  s.dir.write("scripts/helpers/name.js", "export default function name() { return 'helper'; }\n");
  CHECK(s.run(R"(
import { add } from './vec.mjs';
import name from './helpers/name.js';
import * as again from 'scripts/vec';
const v = add([1, 2], [3, 4]);
if (v[0] !== 4 || v[1] !== 6 || name() !== 'helper' || again.add !== add) throw new Error('esm');
)", "scripts/main.mjs"));
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  CHECK(!s.run("import x from '../../outside.mjs';", "scripts/bad.mjs"));
  CHECK(s.last_error().find("outside") != std::string::npos);
  // A module that throws at top level fails the load with its line.
  CHECK(!s.run("const a = 1;\nthrow new Error('module boom');\n", "scripts/boom.mjs"));
  CHECK(s.last_error() == "scripts/boom.mjs:2: module boom (entity 1 'Thing')");
  // Top-level await works (the promise jobs run before the load returns).
  CHECK(s.run("const v = await Promise.resolve(5); if (v !== 5) throw new Error('tla');", "scripts/tla.mjs"));
}

TEST_CASE("js_kinex_call_from_registry") {
  Session s;
  CHECK(s.run(R"(
    const r = kinex.call('scene.create_entity', {name: 'Crate', components: {Transform2D: {pos: [1.5, 2]}}});
    if (r.id !== 1) throw new Error('id ' + r.id);
    const same = kinex.scene.get({id: r.id});
    if (same.entity.name !== 'Crate' || same.entity.world.pos[0] !== 1.5) throw new Error('get');
    if (!kinex.commands().includes('physics.raycast')) throw new Error('commands');
    if (typeof kinex.physics.apply_impulse !== 'function') throw new Error('generated');
  )"));
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  REQUIRE(s.scene.find(1));
  CHECK(s.scene.find(1)->transform->pos.x == doctest::Approx(1.5f));
  REQUIRE(!s.journal.entries().empty());
  CHECK(s.journal.entries().front().author == Author::Script);

  // Command errors throw an Error with the code (catchable, with .code).
  CHECK(!s.run("kinex.scene.get({id: 999})"));
  CHECK(s.last_error().find("NotFound") != std::string::npos);
  CHECK(s.run("try { kinex.scene.get({id: 999}); throw new Error('no throw'); } catch (e) { if (e.code !== 'NotFound') throw e; }"));
  CHECK(!s.run("kinex.call('no.such_command')"));
  CHECK(s.last_error().find("UnknownCommand") != std::string::npos);
  // Unsupported values are rejected, not crashed on.
  CHECK(!s.run("kinex.scene.get({id: () => 1})"));
  CHECK(s.last_error().find("function") != std::string::npos);
  CHECK(!s.run("const t = {}; t.self = t; kinex.scene.get(t)"));
  CHECK(!s.run("kinex.scene.get({id: NaN})"));
  CHECK(!s.run("kinex.scene.get([1])"));
  CHECK(!s.run("kinex.scene.query({name: 'x'.repeat(5 * 1024 * 1024)})"));
  CHECK(s.last_error().find("too large") != std::string::npos);
  CHECK(!s.run("let a = []; let r = a; for (let i = 0; i < 100; ++i) { const n = []; r.push(n); r = n; } kinex.scene.query({x: a})"));
  // The API objects cannot be rewired.
  CHECK(s.run("'use strict'; try { kinex.scene = 1; } catch (e) {} if (typeof kinex.scene.get !== 'function') throw new Error('rewired');"));
  CHECK(s.run("try { kinex.scene.get = null; } catch (e) {} if (typeof kinex.scene.get !== 'function') throw new Error('rewired');"));
}

TEST_CASE("js_errors_report_file_line_and_entity") {
  Session s;
  CHECK(!s.vm.run_string(7, "Door", "scripts/door.js", "let a = 1;\nlet b = 2;\nthrow new Error('door is stuck');\n"));
  REQUIRE(!s.vm.errors().empty());
  const ScriptError& e = s.vm.errors().back();
  CHECK(e.file == "scripts/door.js");
  CHECK(e.line == 3);
  CHECK(e.entity == 7);
  CHECK(e.text() == "scripts/door.js:3: door is stuck (entity 7 'Door')");

  // Other error types keep their name.
  CHECK(!s.vm.run_string(7, "Door", "scripts/door2.js", "\nnull.x;\n"));
  CHECK(s.vm.errors().back().line == 2);
  CHECK(s.vm.errors().back().message.find("TypeError") == 0);

  // Syntax errors too.
  CHECK(!s.vm.run_string(8, "Bad", "scripts/bad.js", "let x = = 1;"));
  CHECK(s.vm.errors().back().file == "scripts/bad.js");
  CHECK(s.vm.errors().back().line == 1);
  CHECK(s.vm.errors().back().entity == 8);
  CHECK(s.vm.errors().back().message.find("SyntaxError") == 0);

  // Errors inside event handlers carry the entity of the script that connected them,
  // and the line inside the handler (not the prelude).
  CHECK(s.vm.run_string(9, "Clock", "scripts/clock.js",
                        "kinex.Heartbeat.connect((dt) => {\n  throw new Error('tick ' + dt);\n});\n"));
  s.vm.heartbeat(0.5);
  CHECK(s.vm.errors().back().text() == "scripts/clock.js:2: tick 0.5 (entity 9 'Clock')");
  // A command error inside a handler points at the script line, not at the prelude.
  CHECK(s.vm.run_string(10, "Getter", "scripts/getter.js",
                        "kinex.Heartbeat.connect(() => {\n\n  kinex.scene.get({id: 4242});\n});\n"));
  s.vm.heartbeat(0.5);
  CHECK(s.vm.errors().back().file == "scripts/getter.js");
  CHECK(s.vm.errors().back().line == 3);
  CHECK(s.vm.errors().back().message.find("NotFound") == 0);
  // Rejected promises nobody handled are errors too.
  CHECK(s.vm.run_string(11, "Async", "scripts/async.js",
                        "async function f() {\n  throw new Error('async boom');\n}\nf();\n"));
  CHECK(s.vm.errors().back().text() == "scripts/async.js:2: async boom (entity 11 'Async')");
  // ... including an async event handler.
  CHECK(s.vm.run_string(12, "AsyncHandler", "scripts/ah.js",
                        "kinex.Heartbeat.connect(async () => {\n  await null;\n  throw new Error('later');\n});\n"));
  const auto before = s.vm.errors_total();
  s.vm.heartbeat(0.5);
  CHECK(s.vm.errors_total() > before);
  CHECK(s.last_error() == "scripts/ah.js:3: later (entity 12 'AsyncHandler')");
}

TEST_CASE("js_events_heartbeat_and_touched") {
  Session s;
  CHECK(s.vm.run_string(3, "Box", "scripts/box.js", R"(
    let total = 0;
    const hits = [];
    kinex.Heartbeat.connect((dt) => { total += dt; });
    script.Touched.connect((other, sensor) => { hits.push([other, sensor]); });
    const c = kinex.Heartbeat.connect(() => { throw new Error('disconnected handler ran'); });
    c.disconnect();
    if (c.connected) throw new Error('still connected');
    let once = 0;
    kinex.Heartbeat.once(() => { once += 1; });
    kinex.Heartbeat.connect(() => {
      if (total >= 1 && once === 1)
        kinex.scene.create_entity({name: `after ${hits.length} hits ${hits[1][1]} ${script.Id} ${script.Name}`});
    });
  )"));
  s.vm.touched(3, 11, false);
  s.vm.touched(12, 3, true);
  s.vm.touched(20, 21, false);  // not ours
  for (int i = 0; i < 60; ++i) s.vm.heartbeat(1.0 / 60.0);
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  REQUIRE(s.scene.size() >= 1);
  CHECK(s.scene.find(1)->name == "after 2 hits true 3 Box");
}

TEST_CASE("js_runaway_script_is_stopped") {
  Session s;
  s.vm.set_time_budget_ms(50);
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!s.run("while (true) {}"));
  CHECK(s.last_error().find("time budget") != std::string::npos);
  // try/catch cannot swallow the budget.
  CHECK(!s.run("while (true) { try { while (true) {} } catch (e) {} }"));
  CHECK(s.last_error().find("time budget") != std::string::npos);
  // Nor a promise chain that never ends.
  CHECK(s.run("const f = () => Promise.resolve().then(f); f();"));
  CHECK(s.last_error().find("stopped") != std::string::npos);
  CHECK(s.vm.budget_trips() >= 3);
  {  // the stopped script's job chain is throttled: soon a call no longer trips
    s.vm.set_time_budget_ms(1000);  // loading a realm alone can take tens of ms under ASan
    bool clean = false;
    for (int i = 0; i < 20 && !clean; ++i) {
      const auto trips = s.vm.budget_trips();
      CHECK(s.run("let x = 1;"));
      clean = s.vm.budget_trips() == trips;
    }
    CHECK(clean);
    s.vm.set_time_budget_ms(50);
  }
  // A catastrophic regex is interrupted as well.
  CHECK(!s.run("/(a+)+b/.test('a'.repeat(40) + 'c')"));
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  CHECK(secs < 10.0);
  // Deep recursion is a RangeError, not a crash.
  CHECK(!s.run("const r = (n) => r(n + 1) + 1; r(0);"));
  CHECK(s.last_error().find("RangeError") != std::string::npos);
  CHECK(s.run(R"(
    let depth = 0;
    const r = (n) => { depth = n; r(n + 1); };
    try { r(0); } catch (e) { if (!(e instanceof RangeError)) throw e; }
    print('JS recursion depth before RangeError:', depth);
    if (depth < 150) throw new Error('only ' + depth + ' nested calls');
  )"));
  // print / console go to the log, not stdout.
  CHECK(s.run("print('hello', 1); console.log('obj', {a: 1}); console.warn('w'); console.error(new TypeError('t'));"));
}

TEST_CASE("js_memory_is_capped") {
  Session s;
  s.vm.set_memory_limit_bytes(64u << 20);
  CHECK(!s.run("const big = 'x'.repeat(200 * 1024 * 1024);"));
  CHECK(s.last_error().find("memory") != std::string::npos);
  CHECK(!s.run("const t = []; for (let i = 0; i < 1e9; ++i) t.push({i});"));
  CHECK(s.vm.memory_used_bytes() < (80u << 20));
  CHECK(s.run("const x = 1 + 1;"));  // still usable
}

TEST_CASE("js_script_effects_allowlist") {
  Session s;
  CHECK(s.run("kinex.scene.create_entity({name: 'ok'})"));
  CHECK(s.run("kinex.scene.query({})"));
  CHECK(!s.run("kinex.journal.undo({})"));
  CHECK(s.last_error().find("EffectDenied") != std::string::npos);
  CHECK(!s.run("kinex.call('journal.undo', {})"));
  CHECK(s.run("try { kinex.journal.undo({}); } catch (e) { if (e.code !== 'EffectDenied') throw e; }"));
  s.vm.set_allowed_effects({});
  CHECK(!s.run("kinex.scene.create_entity({name: 'no'})"));
  CHECK(s.run("kinex.scene.query({})"));
}

TEST_CASE("js_math_and_clock_are_deterministic") {
  Session s;
  s.vm.seed_random(1234);
  // Math.* returns exactly d3::detmath's bits; the script hands them back through a command.
  CHECK(s.run(R"(
    const xs = [0.1, 0.7, 1.3, 2.9, -4.2, 123.456];
    const out = [];
    for (const x of xs) out.push(Math.sin(x), Math.cos(x), Math.tan(x), Math.exp(x / 10), Math.atan2(x, 1.5),
                                 Math.pow(Math.abs(x), 1.7), Math.log(Math.abs(x)), Math.sqrt(Math.abs(x)));
    kinex.scene.create_entity({name: 'bits', tags: out.map((v) => v.toString())});
    const r1 = Math.random(), r2 = Math.random();
    kinex.scene.create_entity({name: 'rand', tags: [r1.toString(), r2.toString()]});
    if (Date.now() !== 0 || performance.now() !== 0 || new Date().getTime() !== 0) throw new Error('clock');
    kinex.Heartbeat.connect(() => kinex.scene.create_entity({name: 'now ' + Date.now() + ' ' + new Date().toISOString()}));
    const d = new Date(2026, 0, 2, 3, 4, 5);
    if (d.getHours() !== 3 || d.getTimezoneOffset() !== 0 || d.toISOString() !== '2026-01-02T03:04:05.000Z')
      throw new Error('date utc ' + d.toISOString());
    if (Math.hypot(3, 4) !== 5 || Math.cbrt(27) !== 3 || Math.log1p(0) !== 0 || Math.expm1(0) !== 0) throw new Error('derived');
  )"));
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  const Entity* bits = s.scene.find(1);
  REQUIRE(bits);
  const double xs[] = {0.1, 0.7, 1.3, 2.9, -4.2, 123.456};
  std::size_t k = 0;
  for (double x : xs) {
    const double want[] = {detmath::sin(x),       detmath::cos(x),        detmath::tan(x),
                           detmath::exp(x / 10),  detmath::atan2(x, 1.5), detmath::pow(std::fabs(x), 1.7),
                           detmath::log(std::fabs(x)), detmath::sqrt(std::fabs(x))};
    for (double w : want) {
      REQUIRE(k < bits->tags.size());
      CHECK(std::stod(bits->tags[k]) == w);  // JS prints the shortest round-trip form
      ++k;
    }
  }
  Rng rng(1234);
  const double r1 = rng.next_double(), r2 = rng.next_double();
  const Entity* rand = s.scene.find(2);
  REQUIRE(rand);
  CHECK(std::stod(rand->tags[0]) == r1);
  CHECK(std::stod(rand->tags[1]) == r2);
  for (int i = 0; i < 3; ++i) s.vm.heartbeat(1.0 / 60.0);
  REQUIRE(s.scene.find(5));
  CHECK(s.scene.find(5)->name == "now 50 1970-01-01T00:00:00.050Z");
}

TEST_CASE("js_unload_reload_and_changed_module") {
  Session s;
  s.dir.write("scripts/lib.js", "module.exports = { v: 1 };");
  s.dir.write("scripts/a.js", "const lib = require('./lib'); kinex.Heartbeat.connect(() => kinex.scene.create_entity({name: 'a' + lib.v}));");
  CHECK(s.vm.load_script(5, "A", "scripts/a.js"));
  CHECK(s.vm.has_script(5));
  CHECK(!s.vm.modules_changed());
  s.vm.heartbeat(0.1);
  CHECK(s.scene.find(1)->name == "a1");
  s.dir.write("scripts/lib.js", "module.exports = { v: 2 };");
  CHECK(s.vm.modules_changed());
  CHECK(s.vm.unload_script(5) == 1);
  CHECK(!s.vm.has_script(5));
  s.vm.clear_modules();
  s.vm.heartbeat(0.1);  // nothing fires
  CHECK(s.scene.size() == 1);
  CHECK(s.vm.load_script(5, "A", "scripts/a.js"));
  s.vm.heartbeat(0.1);
  CHECK(s.scene.find(2)->name == "a2");
  CHECK(s.vm.script_count() == 1);
}

TEST_CASE("script_host_routes_by_extension_and_orders_by_entity") {
  TempDir dir;
  Registry reg;
  register_builtin_commands(reg);
  Journal journal{reg};
  Scene scene;
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.fs_root = dir.path;
  journal.bind(ctx);
  ScriptHost host;
  host.bind(&ctx, dir.path);
  // Entities 2 (JS), 3 (Luau), 4 (JS), 5 (Luau): every Heartbeat appends to one entity's tags in id order.
  CHECK(host.run_string(9, "Log", "scripts/log.luau", "kinex.scene.create_entity({name = 'log'})"));
  for (int id : {2, 4})
    CHECK(host.run_string(id, "J", "scripts/j.js",
                          "kinex.Heartbeat.connect(() => { const e = kinex.scene.get({id: 1}).entity; "
                          "kinex.scene.set({id: 1, tags: [...(e.tags || []), 'js" + std::to_string(id) + "']}); });"));
  for (int id : {5, 3})
    CHECK(host.run_string(id, "L", "scripts/l.luau",
                          "kinex.Heartbeat:Connect(function() local e = kinex.scene.get({id = 1}).entity "
                          "local t = table.clone(e.tags or {}) table.insert(t, 'lu" + std::to_string(id) + "') "
                          "kinex.scene.set({id = 1, tags = t}) end)"));
  CHECK(host.script_count() == 5);
  host.heartbeat(1.0 / 60.0);
  CHECK(host.errors().empty());
  REQUIRE(scene.find(1));
  CHECK(scene.find(1)->tags == std::vector<std::string>{"js2", "lu3", "js4", "lu5"});
  // One error log for both VMs.
  CHECK(!host.run_string(6, "E1", "scripts/e.js", "throw new Error('js fails')"));
  CHECK(!host.run_string(7, "E2", "scripts/e.luau", "error('luau fails')"));
  REQUIRE(host.errors().size() == 2);
  CHECK(host.errors()[0].text() == "scripts/e.js:1: js fails (entity 6 'E1')");
  CHECK(host.errors()[1].text() == "scripts/e.luau:1: luau fails (entity 7 'E2')");
  CHECK(host.errors_total() == 2);
  CHECK(host.unload_script(2) == 1);
  CHECK(!host.has_script(2));
}

TEST_CASE("script_event_bus_is_generic") {
  // A module (input, UI...) registers its events once; both VMs expose them.
  ScriptEventDesc key;
  key.name = "TestKeyDown";
  key.scope = ScriptEventDesc::Scope::Global;
  key.doc = "test event";
  key.args = {{"key", "string", "", "key name"}};
  CHECK(add_script_event(key));
  CHECK_FALSE(add_script_event(key));  // duplicate
  ScriptEventDesc bad;
  bad.name = "lowercase";
  CHECK_FALSE(add_script_event(bad));
  ScriptEventDesc click;
  click.name = "TestClicked";
  click.scope = ScriptEventDesc::Scope::Entity;
  click.args = {{"button", "integer", "", ""}, {"pos", "object", "m", ""}};
  CHECK(add_script_event(click));
  REQUIRE(find_script_event("TestKeyDown"));

  TempDir dir;
  Registry reg;
  register_builtin_commands(reg);
  Journal journal{reg};
  Scene scene;
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.fs_root = dir.path;
  journal.bind(ctx);
  ScriptHost host;
  host.bind(&ctx, dir.path);
  CHECK(host.run_string(1, "J", "scripts/j.js",
                        "kinex.TestKeyDown.connect((k) => kinex.scene.create_entity({name: 'js ' + k}));\n"
                        "script.TestClicked.connect((b, p) => kinex.scene.create_entity({name: `js click ${b} ${p[0]}`}));"));
  CHECK(host.run_string(2, "L", "scripts/l.luau",
                        "kinex.TestKeyDown:Connect(function(k) kinex.scene.create_entity({name = 'luau ' .. k}) end)\n"
                        "script.TestClicked:Connect(function(b, p) kinex.scene.create_entity({name = 'luau click ' .. b .. ' ' .. p[1]}) end)"));
  host.emit(ScriptEvent{"TestKeyDown", kNoEntity, json::array({"Space"})});
  host.emit(ScriptEvent{"TestClicked", 2, json::array({1, json::array({2.5, 0})})});
  host.emit(ScriptEvent{"NoSuchEvent", kNoEntity, json::array()});  // ignored
  CHECK_MESSAGE(host.errors().empty(), (host.errors().empty() ? "" : host.errors().back().text()));
  std::vector<std::string> names;
  for (const auto& [id, e] : scene.entities()) names.push_back(e.name);
  CHECK(names == std::vector<std::string>{"js Space", "luau Space", "luau click 1 2.5"});
}

TEST_CASE("js_guide_examples_run") {
  // The examples of docs/scripting.md and skills/d3-scripting (door, timer, coin) work as printed.
  Session s;
  CHECK(s.run("for (let i = 0; i < 20; ++i) kinex.scene.create_entity({name: 'e' + (i + 1), "
              "components: {Transform2D: {pos: [0, 0]}}});"));
  REQUIRE(s.scene.size() == 20);
  // Door (skill skeleton): touched by the player (id 2), it rises 2 m at 1 m/s.
  CHECK(s.vm.run_string(4, "Door", "scripts/door.js", R"(// @ts-check
const PLAYER_ID = 2;
let opening = false;
let lifted = 0;
script.Touched.connect((otherId) => {
  if (otherId === PLAYER_ID) opening = true;
});
kinex.Heartbeat.connect((dt) => {
  if (!opening || lifted >= 2) return;
  const step = Math.min(1.0 * dt, 2 - lifted);
  lifted += step;
  const pos = kinex.scene.get({ id: script.Id }).entity.world.pos;
  kinex.scene.set({ id: script.Id, components: { Transform2D: { pos: [pos[0], pos[1] + step] } } });
});
)"));
  // Timer (guide section 4).
  CHECK(s.vm.run_string(6, "Timer", "scripts/timer.js", R"(
function after(seconds, fn) {
  let left = seconds;
  const c = kinex.Heartbeat.connect((dt) => {
    left -= dt;
    if (left <= 0) {
      c.disconnect();
      fn();
    }
  });
  return c;
}
after(2, () => kinex.scene.set({ id: script.Id, name: 'rang at ' + Date.now() }));
)"));
  // Coin (guide section 13): score entity 20, player 2.
  CHECK(s.vm.run_string(5, "Coin", "scripts/coin.js", R"(
const SCORE_ID = 20;
const PLAYER_ID = 2;
let taken = false;
script.Touched.connect((otherId) => {
  if (taken || otherId !== PLAYER_ID) return;
  taken = true;
  const score = kinex.scene.get({ id: SCORE_ID }).entity;
  const n = Number((score.tags ?? []).find((t) => t.startsWith("score:"))?.slice(6) ?? 0) + 1;
  kinex.scene.set({ id: SCORE_ID, name: `Score ${n}`, tags: [`score:${n}`] });
  kinex.scene.delete_entity({ id: script.Id });
});
)"));
  s.vm.touched(2, 4, false);
  s.vm.touched(5, 2, false);
  s.vm.touched(5, 2, false);  // already taken
  for (int i = 0; i < 180; ++i) s.vm.heartbeat(1.0 / 60.0);
  CHECK_MESSAGE(s.vm.errors().empty(), s.last_error());
  CHECK(s.scene.find(4)->transform->pos.y == doctest::Approx(2.0f).epsilon(1e-4));
  CHECK(s.scene.find(6)->name.rfind("rang at 20", 0) == 0);  // ~2000 ms of simulation time
  CHECK(s.scene.find(20)->name == "Score 1");
  CHECK(s.scene.find(5) == nullptr);
}

TEST_CASE("js_review_fixes_unbounded_loops_and_time_zone") {
  Session s;
  s.vm.set_time_budget_ms(200);
  // Generic Array methods over an absurd length are refused instead of looping in C for hours.
  const auto t0 = std::chrono::steady_clock::now();
  for (const char* src : {"Array.prototype.join.call({length: 2 ** 53 - 1}, '')",
                          "Array.prototype.reverse.call({length: 2 ** 53 - 1})",
                          "Array.prototype.copyWithin.call({length: 2 ** 53 - 1}, 0, 1)",
                          "Array.prototype.fill.call({length: 2 ** 40}, 0)",
                          "const a = []; a.length = 2 ** 32 - 1; a.join('')",
                          "Array.prototype.shift.call({length: 2 ** 53 - 1})",
                          "Array.from({length: 2 ** 40})", "[].concat({length: 2 ** 40, [Symbol.isConcatSpreadable]: true})"}) {
    CAPTURE(src);
    CHECK(!s.run(src));
    CHECK(s.last_error().find("RangeError") != std::string::npos);
  }
  CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 5.0);
  // Ordinary use is unaffected.
  CHECK(s.run(R"(
    const a = [3, 1, 2];
    if (a.join('-') !== '3-1-2' || a.slice(1).length !== 2 || [...a].sort().join() !== '1,2,3') throw new Error('arrays');
    if (Array.from({length: 3}, (_, i) => i * 2).join() !== '0,2,4' || String([1, [2, 3]]) !== '1,2,3') throw new Error('from');
  )"));
  CHECK_MESSAGE(s.last_error().find("RangeError") != std::string::npos, "previous error stays the last one");
  const auto errors_before = s.vm.errors_total();
  // Date strings without a zone are UTC; getYear/setYear too.
  CHECK(s.run(R"(
    const iso = new Date('2020-01-01T10:00').toISOString();
    if (iso !== '2020-01-01T10:00:00.000Z') throw new Error('iso local ' + iso);
    if (Date.parse('2020-01-01T10:00:00') !== Date.UTC(2020, 0, 1, 10)) throw new Error('parse iso');
    if (Date.parse('2020-01-01') !== Date.UTC(2020, 0, 1)) throw new Error('date only');
    if (Date.parse('2020-01-01T10:00:00+02:00') !== Date.UTC(2020, 0, 1, 8)) throw new Error('offset kept');
    const d = new Date(Date.UTC(1999, 5, 1));
    if (d.getYear() !== 99) throw new Error('getYear');
    d.setYear(5);
    if (d.getUTCFullYear() !== 1905) throw new Error('setYear');
  )"));
  CHECK_MESSAGE(s.vm.errors_total() == errors_before, s.last_error());
  // A handler cut off by its own budget stops its script (it would cost the budget every step).
  // Loading keeps the earlier budget (an ASAN build on a busy machine can need more than 30 ms to
  // compile it); only the handler runs under the small one.
  CHECK(s.vm.run_string(3, "Spin", "scripts/spin.js", "let n = 0;\nkinex.Heartbeat.connect(() => { n++; for (;;) {} });"));
  s.vm.set_time_budget_ms(30);
  s.vm.heartbeat(1.0 / 60.0);
  CHECK(s.last_error().find("stopped") != std::string::npos);
  const auto t1 = std::chrono::steady_clock::now();
  for (int i = 0; i < 5; ++i) s.vm.heartbeat(1.0 / 60.0);
  CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count() < 0.1);
}
