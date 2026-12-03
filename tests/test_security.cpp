// Security regressions (Q1 lens): hostile project files, scripts and MCP input
// must give an error, never a crash, hang or escape from the project folder.
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/rng.h"
#include "physics2d/physics_box2d.h"
#include "render2d/light2d.h"
#include "runtime/world.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"
#include "script/luau_vm.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()) ^
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)));
    path = fs::temp_directory_path() / ("kinex_sec_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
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

struct ScriptSession {
  TempDir dir;
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Context ctx;
  LuauVM vm;
  ScriptSession() {
    register_builtin_commands(reg);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.fs_root = dir.path;
    journal.bind(ctx);
    vm.bind(&ctx, dir.path);
  }
  bool run(const std::string& src) { return vm.run_string(1, "Thing", "scripts/test.luau", src); }
  std::string last_error() const { return vm.errors().empty() ? "" : vm.errors().back().text(); }
};

std::string deep_array(std::size_t depth) { return std::string(depth, '[') + std::string(depth, ']'); }

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

// A 1 m grid far from the origin: float steps of 1.0 stop advancing at ~1.7e7,
// the old loop then never ended (screenshot {grid:true} hung the MCP server).
TEST_CASE("sec_grid_far_from_origin_terminates") {
  Scene scene;
  const EntityId cam = scene.create("Camera");
  Entity* e = scene.find(cam);
  e->transform = Transform2D{};
  e->transform->pos = {1.0e8f, -1.0e8f};
  e->camera = Camera2D{};
  auto light = make_light2d_raypath();
  Frame2D f;
  FrameOptions fo;
  fo.grid = true;
  const auto t0 = std::chrono::steady_clock::now();
  build_scene_frame(scene, f, *light, 320, 200, nullptr, false, &fo);
  CHECK(seconds_since(t0) < 2.0);
  CHECK(f.sprites.size() < 2000);

  // Region given directly (MCP screenshot "region").
  fo.use_region = true;
  fo.region_min = {1.0e8f, 1.0e8f};
  fo.region_max = {1.0000002e8f, 1.0000002e8f};
  build_scene_frame(scene, f, *light, 320, 200, nullptr, false, &fo);
  CHECK(f.sprites.size() < 2000);
}

// Deeply nested JSON in a project/scene file must be a load error with the file
// name, not a stack overflow (16 MB allows millions of levels).
TEST_CASE("sec_scene_file_deep_json_is_error") {
  TempDir t;
  t.write("scenes/main/scene.json", R"({"format":)" + deep_array(200000) + R"(,"version":1})");
  Scene s;
  SceneIoError io;
  CHECK_FALSE(load_scene_folder(t.path / "scenes/main", s, io));
  CHECK(io.text().find("scene.json") != std::string::npos);

  t.write("kinex.project.json", R"({"format":"kinex.project","version":1,"name":)" + deep_array(200000) + "}");
  Project p;
  std::string err;
  CHECK_FALSE(load_project_file(t.path, p, err));
  CHECK(err.find("deep") != std::string::npos);
}

// Parent chains are bounded: a scene file with a very long chain is refused
// (world_transform is O(depth) per entity -> O(n^2) per frame otherwise).
TEST_CASE("sec_scene_hierarchy_depth_is_capped") {
  TempDir t;
  t.write("scenes/main/scene.json", R"({"format":"kinex.scene","version":1})");
  const int n = static_cast<int>(kMaxHierarchyDepth) + 10;
  for (int i = 1; i <= n; ++i)
    t.write("scenes/main/entities/" + std::to_string(i) + ".json",
            json{{"id", i}, {"name", "e"}, {"parent", i - 1}}.dump());
  Scene s;
  SceneIoError io;
  CHECK_FALSE(load_scene_folder(t.path / "scenes/main", s, io));
  CHECK(io.text().find("deep") != std::string::npos);

  // Same limit through the scene API (scene.create_entity / scene.set parent).
  Scene live;
  EntityId parent = kNoEntity;
  for (std::size_t i = 0; i < kMaxHierarchyDepth; ++i) {
    std::string err;
    const EntityId id = live.create("c", parent, kNoEntity, &err);
    REQUIRE_MESSAGE(id != kNoEntity, err);
    parent = id;
  }
  std::string err;
  CHECK(live.create("too deep", parent, kNoEntity, &err) == kNoEntity);
  CHECK(err.find("deep") != std::string::npos);
  const EntityId loose = live.create("loose");
  CHECK_FALSE(live.set_parent(loose, parent, &err));
}

// Huge scales multiply along the parent chain into +inf; Box2D asserts (debug)
// or corrupts its broadphase (release) on non-finite poses/extents.
TEST_CASE("sec_physics_skips_nonfinite_world_transform") {
  Scene scene;
  EntityId parent = kNoEntity;
  for (int i = 0; i < 8; ++i) {
    const EntityId id = scene.create("s", parent);
    Entity* e = scene.find(id);
    e->transform = Transform2D{};
    e->transform->scale = {1.0e6f, 1.0e6f};
    e->transform->pos = {1.0e6f, 1.0e6f};
    parent = id;
  }
  const EntityId leaf = scene.create("leaf", parent);
  Entity* e = scene.find(leaf);
  e->transform = Transform2D{};
  e->body = RigidBody2D{};
  e->body->type = BodyType::Dynamic;
  e->collider = Collider2D{};
  auto phys = make_physics_box2d();
  std::string err;
  phys->build(scene, err);  // ok or a clean error; must not abort
  CHECK(phys->body_count() == 0);
  phys->step(1.0 / 60.0);
}

// Finite but enormous impulses must not drive bodies to inf/NaN.
TEST_CASE("sec_physics_huge_impulse_stays_finite") {
  Scene scene;
  const EntityId id = scene.create("box");
  Entity* e = scene.find(id);
  e->transform = Transform2D{};
  e->body = RigidBody2D{};
  e->body->type = BodyType::Dynamic;
  e->collider = Collider2D{};
  auto phys = make_physics_box2d();
  std::string err;
  REQUIRE(phys->build(scene, err));
  phys->apply_impulse(id, {3.0e38f, -3.0e38f}, nullptr);
  for (int i = 0; i < 30; ++i) phys->step(1.0 / 60.0);
  vec2 pos{}, vel{};
  float rot = 0;
  REQUIRE(phys->body_state(id, pos, rot, vel));
  CHECK(std::isfinite(pos.x));
  CHECK(std::isfinite(pos.y));
  CHECK(std::isfinite(vel.x));
}

// The Luau heap is capped: one script cannot take all of the machine's memory.
TEST_CASE("sec_luau_memory_is_capped") {
  ScriptSession s;
  s.vm.set_memory_limit_bytes(64u << 20);
  CHECK_FALSE(s.run("local big = string.rep('x', 200 * 1024 * 1024)"));
  CHECK(s.last_error().find("memory") != std::string::npos);
  CHECK_FALSE(s.run("local t = {} for i = 1, 1e9 do t[i] = i end"));
  // The VM is still usable afterwards.
  CHECK(s.run("local x = 1 + 1"));
}

// The shared Signal metatable is frozen: one script cannot rewire another
// script's Connect / handlers.
TEST_CASE("sec_luau_signal_metatable_is_frozen") {
  ScriptSession s;
  CHECK_FALSE(s.run("local mt = getmetatable(kinex.Heartbeat); mt.Connect = function() end"));
  CHECK_FALSE(s.run("setmetatable(kinex.Heartbeat, nil)"));
  CHECK(s.run("local n = 0; kinex.Heartbeat:Connect(function() n = n + 1 end)"));
}

// Scripts may only call commands whose effects are in the script allowlist
// (default scene.write + physics.write + read-only); .d3/policy.json can narrow
// it, and can never grant more than the ceiling.
TEST_CASE("sec_luau_script_effects_allowlist") {
  ScriptSession s;
  CHECK(s.run("kinex.scene.create_entity({name = 'ok'})"));
  CHECK(s.run("local r = kinex.scene.query({})"));
  CHECK_FALSE(s.run("kinex.journal.undo({})"));
  CHECK(s.last_error().find("EffectDenied") != std::string::npos);
  CHECK_FALSE(s.run("kinex.call('journal.undo', {})"));

  s.vm.set_allowed_effects({});  // read-only scripts
  CHECK_FALSE(s.run("kinex.scene.create_entity({name = 'no'})"));
  CHECK(s.run("local r = kinex.scene.query({})"));

  TempDir t;
  std::string warn;
  CHECK(load_script_effects(t.path, warn) == default_script_effects());  // no policy file
  t.write(".d3/policy.json", R"({"script_effects":["scene.write","fs.write","process.run"]})");
  std::set<std::string> eff = load_script_effects(t.path, warn);
  CHECK(eff == std::set<std::string>{"scene.write"});
  CHECK(warn.find("fs.write") != std::string::npos);
  t.write(".d3/policy.json", "{not json");
  eff = load_script_effects(t.path, warn);
  CHECK(eff.empty());  // a broken policy fails closed
}

// Unknown command names are not fuzzy-matched when huge (edit distance is O(n*m)).
TEST_CASE("sec_unknown_huge_command_name_is_fast") {
  Registry reg;
  register_builtin_commands(reg);
  Context ctx;
  const auto t0 = std::chrono::steady_clock::now();
  const Result r = reg.call(ctx, std::string(8u << 20, 'x'), json::object(), Author::Agent);
  CHECK_FALSE(r.ok);
  CHECK(r.error_code == "UnknownCommand");
  CHECK(r.error_text.size() < 2048);
  CHECK(seconds_since(t0) < 1.0);
}

// Log lines carry no raw control characters: a name like "x\n[error] ..." cannot
// forge extra lines in logs_read.
TEST_CASE("sec_log_escapes_control_chars") {
  Log::clear_recent();
  Log::info("entity '{}'", std::string("x\n[error] forged\r\x1b[2J"));
  const auto lines = Log::recent(10);
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].find('\n') == std::string::npos);
  CHECK(lines[0].find('\r') == std::string::npos);
  CHECK(lines[0].find('\x1b') == std::string::npos);
  CHECK(lines[0].find("\\n[error] forged") != std::string::npos);
}

// Windows path tricks: trailing dots/spaces, superscript COM/LPT devices.
TEST_CASE("sec_resolve_inside_windows_tricks") {
  TempDir t;
  fs::create_directories(t.path / "root" / "inner");
  t.write("secret.txt", "SECRET");
  const fs::path root = t.path / "root";
  fs::path out;
  std::string err;
  for (const char* p : {"COM\xC2\xB9", "lpt\xC2\xB2.txt", "COM\xC2\xB3 .log", "x/CONIN$", "nul.", "aux .txt"})
    CHECK_MESSAGE(!resolve_inside(root, p, out, err), p);
  // Whatever is accepted must not open the file outside the root.
  for (const char* p : {".. /secret.txt", "inner/.. /../secret.txt", ".../secret.txt", "../ /secret.txt",
                        ".. ./secret.txt", "inner\\..\\..\\secret.txt", "./../secret.txt", "inner/../../secret.txt",
                        "..\\secret.txt", "....//secret.txt"}) {
    if (!resolve_inside(root, p, out, err)) continue;
    std::ifstream f(out, std::ios::binary);
    std::string text;
    if (f) std::getline(f, text);
    CHECK_MESSAGE(text != "SECRET", p);
  }
}

#ifdef _WIN32
// A scene folder whose entities/ is a junction pointing outside the project:
// project.save must not write or delete files there.
TEST_CASE("sec_scene_save_refuses_redirected_entities_dir") {
  TempDir t;
  fs::create_directories(t.path / "victim");
  t.write("victim/7.json", "precious");
  fs::create_directories(t.path / "proj/scenes/main");
  const std::string cmd = "mklink /J \"" + (t.path / "proj/scenes/main/entities").make_preferred().string() +
                          "\" \"" + (t.path / "victim").make_preferred().string() + "\" >nul 2>nul";
  if (std::system(cmd.c_str()) != 0) {
    MESSAGE("mklink /J not available; skipped");
    return;
  }
  Scene scene;
  scene.name = "main";
  scene.create("Camera");
  std::string err;
  CHECK_FALSE(save_scene_folder(scene, t.path / "proj/scenes/main", err));
  CHECK(fs::exists(t.path / "victim/7.json"));
  CHECK_FALSE(fs::exists(t.path / "victim/1.json"));
  Scene loaded;
  SceneIoError io;
  t.write("proj/scenes/main/scene.json", R"({"format":"kinex.scene","version":1})");
  CHECK_FALSE(load_scene_folder(t.path / "proj/scenes/main", loaded, io));
}
#endif
