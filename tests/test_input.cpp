// Input: events, edges, actions, screen <-> world, input.* commands, script events,
// deterministic injection and replay, MCP playtest_step with an input list.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "commands/builtin.h"
#include "core/rng.h"
#include "input/input.h"
#include "mcp/server_stdio.h"
#include "runtime/mcp_runtime.h"
#include "runtime/world.h"
#include "scene/serialize_json.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

const fs::path kTemplate = fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty";

struct TempProject {
  fs::path path;
  TempProject() {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_input_test_" + std::to_string(rng.next_u32()));
    fs::copy(kTemplate, path, fs::copy_options::recursive);
  }
  ~TempProject() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  void write(const std::string& rel, const std::string& text) {
    fs::create_directories((path / rel).parent_path());
    std::ofstream(path / rel, std::ios::binary) << text;
  }
};

InputEvent key(const char* name, bool down) {
  InputEvent e;
  e.type = InputEvent::Type::Key;
  e.code = key_code(name);
  e.down = down;
  return e;
}

Result call(World& w, const std::string& name, json params = json::object()) {
  return w.registry().call(w.context(), name, params, Author::Agent);
}

std::string scene_dump(const Scene& s) {
  json all = json::array();
  for (const auto& [id, e] : s.entities()) all.push_back(entity_to_json(e));
  return all.dump();
}

// Moves the box (entity 3) with keys and clicks: the game logic of the replay tests.
constexpr const char* kMover = R"LUA(
kinex.KeyDown:Connect(function(key)
  if key == "Space" then kinex.physics.apply_impulse({ id = 3, impulse = { 0, 4 } }) end
end)
kinex.MouseDown:Connect(function(button, x, y)
  local m = kinex.input.mouse()
  kinex.physics.apply_impulse({ id = 3, impulse = { (m.world[1] - 0) * 0.1, 0 } })
end)
kinex.Heartbeat:Connect(function(dt)
  if kinex.input.action({ name = "right" }).down then
    kinex.physics.apply_impulse({ id = 3, impulse = { 0.05, 0 } })
  end
end)
)LUA";

}  // namespace

TEST_CASE("input_key_edges_and_tap_in_one_step") {
  InputSystem in;
  in.schedule(key("A", true), 1);
  in.begin_step(1);
  CHECK(in.key_down(key_code("A")));
  CHECK(in.key_pressed(key_code("A")));
  in.begin_step(2);
  CHECK(in.key_down(key_code("A")));
  CHECK_FALSE(in.key_pressed(key_code("A")));
  in.schedule(key("A", false), 3);
  in.begin_step(3);
  CHECK_FALSE(in.key_down(key_code("A")));
  CHECK(in.key_released(key_code("A")));
  // Down and up inside one step: pressed and released, not down.
  in.schedule(key("B", true), 4);
  in.schedule(key("B", false), 4);
  std::vector<ScriptInputEvent> evs;
  in.begin_step(4, &evs);
  CHECK(in.key_pressed(key_code("B")));
  CHECK(in.key_released(key_code("B")));
  CHECK_FALSE(in.key_down(key_code("B")));
  REQUIRE(evs.size() == 2);
  CHECK(evs[0].name == "KeyDown");
  CHECK(evs[0].args[0] == "B");
  CHECK(evs[1].name == "KeyUp");
}

TEST_CASE("input_actions_bind_value_edges") {
  InputSystem in;
  std::string err;
  REQUIRE(in.bind("jump", {"key:Space", "gamepad:a", "mouse:left"}, err));
  REQUIRE(in.bind("right", {"key:D", "gamepad:leftx+"}, err));
  CHECK_FALSE(in.bind("bad", {"key:NoSuchKey"}, err));
  CHECK(err.find("NoSuchKey") != std::string::npos);
  CHECK_FALSE(in.bind("bad", {"joystick:1"}, err));

  InputEvent axis;
  axis.type = InputEvent::Type::PadAxis;
  axis.code = pad_axis_code("leftx");
  axis.x = 0.75f;
  in.schedule(axis, 1);
  in.schedule(key("Space", true), 1);
  std::vector<ScriptInputEvent> evs;
  in.begin_step(1, &evs);
  CHECK(in.action_value("right") == doctest::Approx(0.75f));
  CHECK(in.action_down("right"));
  CHECK(in.action_pressed("jump"));
  int actions = 0;
  for (const auto& e : evs)
    if (e.name == "Action") ++actions;
  CHECK(actions == 2);  // jump and right went down
  in.schedule(key("Space", false), 2);
  in.begin_step(2);
  CHECK(in.action_released("jump"));
  CHECK_FALSE(in.action_down("jump"));
}

TEST_CASE("input_events_json_click_and_tap_expand") {
  std::vector<TimedInputEvent> out;
  std::string err;
  REQUIRE(input_events_from_json(json{{"type", "click"}, {"x", 10}, {"y", 20}, {"at", 3}}, out, err));
  REQUIRE(out.size() == 3);  // move, down at 3, up at 4
  CHECK(out[0].event.type == InputEvent::Type::MouseMove);
  CHECK(out[1].at == 3);
  CHECK(out[2].at == 4);
  CHECK_FALSE(out[2].event.down);
  out.clear();
  REQUIRE(input_events_from_json(json{{"type", "tap"}, {"key", "Space"}}, out, err));
  CHECK(out.size() == 2);
  CHECK_FALSE(input_events_from_json(json{{"type", "key"}, {"key", "Nope"}, {"down", true}}, out, err));
  CHECK_FALSE(input_events_from_json(json{{"type", "touch"}, {"id", 1}}, out, err));
  // Round trip through the recording format.
  InputEvent t;
  t.type = InputEvent::Type::Touch;
  t.code = 2;
  t.phase = InputEvent::Phase::Moved;
  t.x = 5;
  t.y = 6;
  out.clear();
  REQUIRE(input_events_from_json(input_event_to_json(t), out, err));
  CHECK(out[0].event.code == 2);
  CHECK(out[0].event.phase == InputEvent::Phase::Moved);
}

TEST_CASE("input_touch_multi_finger_phases") {
  InputSystem in;
  InputEvent a;
  a.type = InputEvent::Type::Touch;
  a.code = 7;
  a.x = 100;
  a.y = 50;
  InputEvent b = a;
  b.code = 3;
  b.x = 300;
  in.schedule(a, 1);
  in.schedule(b, 1);
  in.begin_step(1);
  REQUIRE(in.touches().size() == 2);
  CHECK(in.touches()[0].id == 3);  // id order
  CHECK(in.touches()[0].phase == InputEvent::Phase::Began);
  in.begin_step(2);
  CHECK(in.touches()[1].phase == InputEvent::Phase::Moved);
  a.phase = InputEvent::Phase::Ended;
  in.schedule(a, 3);
  in.begin_step(3);
  CHECK(in.touches().size() == 2);  // the lifted finger stays for its step
  in.begin_step(4);
  REQUIRE(in.touches().size() == 1);
  CHECK(in.touches()[0].id == 3);
}

TEST_CASE("input_mouse_world_position_under_camera_zoom") {
  ScreenView v;
  v.center = {2.0f, 1.0f};
  v.view_height = 10.0f / 2.0f;  // view_height 10 at zoom 2
  // Centre of a 1280x720 screen = the camera position.
  vec2 w = screen_to_world(v, {640, 360}, 1280, 720);
  CHECK(w.x == doctest::Approx(2.0f));
  CHECK(w.y == doctest::Approx(1.0f));
  // Top-left corner: half the view up and left (5 m high -> 8.889 m wide at 16:9).
  w = screen_to_world(v, {0, 0}, 1280, 720);
  CHECK(w.x == doctest::Approx(2.0f - 0.5f * 5.0f * 1280.0f / 720.0f));
  CHECK(w.y == doctest::Approx(1.0f + 2.5f));
  const vec2 back = world_to_screen(v, w, 1280, 720);
  CHECK(back.x == doctest::Approx(0.0f).epsilon(1e-4));
  CHECK(back.y == doctest::Approx(0.0f).epsilon(1e-4));

  // The same through the scene camera and input.mouse.
  TempProject p;
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(p.path, err), err);
  EntityId cam = kNoEntity;
  for (const auto& [id, e] : world.scene().entities())
    if (e.camera) cam = id;
  REQUIRE(cam != kNoEntity);
  REQUIRE(call(world, "scene.set", json{{"id", cam}, {"components", {{"Camera2D", {{"zoom", 2.0}}}}}}).ok);
  const ScreenView sv = screen_view_of(world.scene());
  REQUIRE(call(world, "input.inject", json{{"events", json::array({json{{"type", "mouse_move"}, {"x", 960}, {"y", 180}}})}}).ok);
  world.step();
  const Result r = call(world, "input.mouse");
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const vec2 expect = screen_to_world(sv, {960, 180}, 1280, 720);
  CHECK(r.value["world"][0].get<float>() == doctest::Approx(expect.x));
  CHECK(r.value["world"][1].get<float>() == doctest::Approx(expect.y));
  // Right of centre by a quarter of the screen = a quarter of the view width at zoom 2.
  const float view_w = sv.view_height * 1280.0f / 720.0f;
  CHECK(expect.x - sv.center.x == doctest::Approx(view_w * 0.25f));
}

TEST_CASE("input_commands_without_a_world_say_no_input") {
  Registry reg;
  register_builtin_commands(reg);
  Context ctx;
  ctx.registry = &reg;
  const Result r = reg.call(ctx, "input.key", json{{"key", "A"}}, Author::Agent);
  CHECK_FALSE(r.ok);
  CHECK(r.error_code == "NoInput");
  CHECK(reg.find("input.inject") != nullptr);
  CHECK(reg.find("input.bind")->effects == std::vector<std::string>{"input.write"});
}

TEST_CASE("input_injection_script_reacts") {
  TempProject p;
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(p.path, err), err);
  REQUIRE(world.scripts().run_string(1, "Probe", "probe.luau", R"LUA(
kinex.KeyDown:Connect(function(key) kinex.scene.set({ id = 1, name = "key " .. key }) end)
kinex.MouseUp:Connect(function(button, x, y) kinex.scene.set({ id = 2, name = button .. " " .. x .. "," .. y }) end)
kinex.Action:Connect(function(name, down, value) if down then kinex.scene.set({ id = 4, name = "action " .. name }) end end)
kinex.Touch:Connect(function(id, phase, x, y) kinex.scene.set({ id = 5, name = "touch " .. id .. " " .. phase }) end)
kinex.input.bind({ action = "jump", sources = { "key:Space", "gamepad:a" } })
)LUA"));
  REQUIRE(world.scripts().errors().empty());
  const Result inj = call(world, "input.inject",
                          json{{"events", json::array({json{{"type", "tap"}, {"key", "Space"}},
                                                       json{{"type", "click"}, {"x", 100}, {"y", 200}, {"at", 2}},
                                                       json{{"type", "touch"}, {"id", 4}, {"phase", "began"},
                                                            {"x", 1}, {"y", 2}, {"at", 5}}})}});
  REQUIRE_MESSAGE(inj.ok, inj.error_text);
  CHECK(inj.value["scheduled"] == 6);
  world.step();
  CHECK(world.scene().find(1)->name == "key Space");
  CHECK(world.scene().find(4)->name == "action jump");
  // Space is up again on step 2.
  world.step();
  CHECK_FALSE(call(world, "input.key", json{{"key", "Space"}}).value["down"].get<bool>());
  CHECK(call(world, "input.key", json{{"key", "Space"}}).value["released"].get<bool>());
  for (int i = 0; i < 4; ++i) world.step();
  CHECK(world.scene().find(2)->name == "left 100,200");
  CHECK(world.scene().find(5)->name == "touch 4 began");
  CHECK(world.scripts().errors().empty());
  // Scripts may bind (input.write) but not inject fake input (input.inject).
  REQUIRE_FALSE(world.scripts().run_string(1, "Bad", "bad.luau",
                                           "kinex.input.inject({ events = { { type = 'tap', key = 'A' } } })"));
  CHECK(world.scripts().errors().back().message.find("EffectDenied") != std::string::npos);
}

// The input events live on the shared script event bus: JavaScript gets them like Luau,
// and both VMs see them in the same step.
TEST_CASE("input_events_reach_javascript_and_luau") {
  TempProject p;
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(p.path, err), err);
  REQUIRE(world.scripts().run_string(1, "ProbeJs", "probe.js", R"JS(
kinex.KeyDown.connect((key) => kinex.scene.set({ id: 1, name: `js key ${key}` }));
kinex.MouseUp.connect((button, x, y) => kinex.scene.set({ id: 2, name: `js ${button} ${x},${y}` }));
kinex.Action.connect((name, down, value) => { if (down) kinex.scene.set({ id: 4, name: `js action ${name} ${value}` }); });
kinex.Touch.connect((id, phase, x, y) => kinex.scene.set({ id: 5, name: `js touch ${id} ${phase}` }));
kinex.input.bind({ action: "jump", sources: ["key:Space"] });
)JS"));
  REQUIRE(world.scripts().run_string(3, "ProbeLuau", "probe.luau", R"LUA(
kinex.KeyUp:Connect(function(key) kinex.scene.set({ id = 3, name = "luau up " .. key }) end)
)LUA"));
  REQUIRE(world.scripts().errors().empty());
  const Result inj = call(world, "input.inject",
                          json{{"events", json::array({json{{"type", "tap"}, {"key", "Space"}},
                                                       json{{"type", "click"}, {"x", 100}, {"y", 200}, {"at", 2}},
                                                       json{{"type", "touch"}, {"id", 4}, {"phase", "began"},
                                                            {"x", 1}, {"y", 2}, {"at", 5}}})}});
  REQUIRE_MESSAGE(inj.ok, inj.error_text);
  world.step();
  CHECK(world.scene().find(1)->name == "js key Space");
  CHECK(world.scene().find(4)->name == "js action jump 1");
  world.step();
  CHECK(world.scene().find(3)->name == "luau up Space");
  for (int i = 0; i < 4; ++i) world.step();
  CHECK(world.scene().find(2)->name == "js left 100,200");
  CHECK(world.scene().find(5)->name == "js touch 4 began");
  CHECK(world.scripts().errors().empty());
  for (const char* ev : {"KeyDown", "KeyUp", "MouseDown", "MouseUp", "MouseMove", "Wheel", "Touch", "Action", "UiClick"}) {
    CAPTURE(ev);
    CHECK(find_script_event(ev) != nullptr);
  }
}

TEST_CASE("input_recorded_run_replays_bit_for_bit") {
  const json events = json::array({json{{"type", "tap"}, {"key", "Space"}, {"at", 3}},
                                   json{{"type", "key"}, {"key", "D"}, {"down", true}, {"at", 10}},
                                   json{{"type", "key"}, {"key", "D"}, {"down", false}, {"at", 40}},
                                   json{{"type", "click"}, {"x", 1000}, {"y", 300}, {"at", 50}},
                                   json{{"type", "tap"}, {"key", "Space"}, {"at", 70}}});
  std::string dump_a, dump_b;
  json recorded;
  std::uint64_t hash_a = 0, hash_b = 0;
  {
    TempProject p;
    p.write("input.json", R"({"actions": {"right": ["key:D", "gamepad:leftx+"]}})");
    World w;
    std::string err;
    REQUIRE_MESSAGE(w.open(p.path, err), err);
    REQUIRE(w.scripts().run_string(1, "Mover", "mover.luau", kMover));
    REQUIRE(call(w, "input.record", json{{"action", "start"}}).ok);
    REQUIRE(call(w, "input.inject", json{{"events", events}}).ok);
    for (int i = 0; i < 120; ++i) w.step();
    const Result rec = call(w, "input.record", json{{"action", "stop"}});
    REQUIRE(rec.ok);
    recorded = rec.value["events"];
    CHECK(w.scripts().errors().empty());
    dump_a = scene_dump(w.scene());
    hash_a = w.physics().state_hash();
  }
  REQUIRE(recorded.size() == 9);  // tap 2 + key 2 + click 3 + tap 2
  {
    TempProject p;
    p.write("input.json", R"({"actions": {"right": ["key:D", "gamepad:leftx+"]}})");
    World w;
    std::string err;
    REQUIRE_MESSAGE(w.open(p.path, err), err);
    REQUIRE(w.scripts().run_string(1, "Mover", "mover.luau", kMover));
    // Replay: the recording's absolute steps back into the queue (steps start at 1).
    for (const json& e : recorded) {
      std::vector<TimedInputEvent> evs;
      std::string perr;
      REQUIRE(input_events_from_json(e, evs, perr));
      for (const auto& t : evs) w.input().schedule(t.event, e["step"].get<std::uint64_t>());
    }
    for (int i = 0; i < 120; ++i) w.step();
    dump_b = scene_dump(w.scene());
    hash_b = w.physics().state_hash();
  }
  CHECK(hash_a == hash_b);
  CHECK(dump_a == dump_b);
  // And the input mattered: without it the box ends elsewhere.
  {
    TempProject p;
    p.write("input.json", R"({"actions": {"right": ["key:D", "gamepad:leftx+"]}})");
    World w;
    std::string err;
    REQUIRE(w.open(p.path, err));
    REQUIRE(w.scripts().run_string(1, "Mover", "mover.luau", kMover));
    for (int i = 0; i < 120; ++i) w.step();
    CHECK(w.scripts().errors().empty());
    CHECK(w.physics().state_hash() != hash_a);
  }
}

TEST_CASE("input_mcp_playtest_step_with_input_list") {
  TempProject p;
  p.write("scripts/probe.luau", R"LUA(
kinex.KeyDown:Connect(function(key) kinex.scene.set({ id = script.Id, name = "pressed " .. key }) end)
)LUA");
  McpRuntime runtime;
  mcp::McpOptions o;
  o.project_dir = p.path;
  auto server = std::make_unique<mcp::McpServer>(o, &runtime);
  std::string err;
  REQUIRE_MESSAGE(server->start(err), err);
  auto tool = [&](const std::string& name, json args) {
    static int id = 0;
    const json req{{"jsonrpc", "2.0"},
                   {"id", ++id},
                   {"method", "tools/call"},
                   {"params", {{"name", name}, {"arguments", std::move(args)}}}};
    return json::parse(server->handle_message(req.dump()));
  };
  json r = tool("scene_set", json{{"id", 1}, {"components", {{"Script", {{"file", "scripts/probe.luau"}}}}}});
  REQUIRE_FALSE(r["result"]["isError"].get<bool>());
  r = tool("playtest_step", json{{"steps", 5}, {"input", json::array({json{{"type", "tap"}, {"key", "W"}, {"at", 2}}})}});
  REQUIRE_MESSAGE(!r["result"]["isError"].get<bool>(), r.dump());
  CHECK(server->context().scene->find(1)->name == "pressed W");
  // A bad event is refused with the reason, nothing runs.
  r = tool("playtest_step", json{{"steps", 1}, {"input", json::array({json{{"type", "key"}, {"key", "Nope"}, {"down", true}}})}});
  CHECK(r["result"]["isError"].get<bool>());
  server.reset();
}
