// Cell world (CellWorld2D over D3 Physics, cells.* commands, coupling with bodies, the
// image by dirty rectangles) and the D3 Physics extras (physics.explain, joints, ropes,
// soft bodies, wind). Built only with KINEX_WITH_D3PHYSICS.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>

#include "cells/cell_sim.h"
#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "physics2d/physics_d3.h"
#include "scene/project.h"
#include "scene/scene.h"
#if defined(KINEX_TEST_RUNTIME)
#include "runtime/shot.h"
#include "runtime/world.h"
#endif

using nlohmann::json;
using namespace d3;

namespace {

std::unique_ptr<ICellSim> make_cells(int w, int h, float cell = 0.05f, int seed = 1) {
  register_builtin_physics_backends();
  CellWorld2D c;
  c.width = w;
  c.height = h;
  c.cell_size = cell;
  c.seed = seed;
  std::string err;
  auto s = make_cell_sim(7, c, {0.0f, 0.0f}, 1.0 / 60.0, err);
  REQUIRE_MESSAGE(s, err);
  return s;
}

std::unique_ptr<IPhysics2D> make_backend(const std::string& name) {
  register_builtin_physics_backends();
  std::string err;
  auto p = make_physics(name, err);
  REQUIRE_MESSAGE(p, err);
  return p;
}

// Sand, water and fire: a wall floor, a sand block that slumps, a water pool, a wood stack
// heated above its ignition point, a line of fire.
void sand_water_fire(ICellSim& c) {
  const auto m = [&](const char* n) {
    const int id = c.find_material(n);
    REQUIRE_MESSAGE(id >= 0, n);
    return id;
  };
  c.fill(m("wall"), 0, 0, 127, 3);
  c.fill(m("sand"), 10, 4, 40, 30);
  c.fill(m("wall"), 60, 4, 61, 30);
  c.fill(m("wall"), 110, 4, 111, 30);
  c.fill(m("water"), 62, 4, 109, 20);
  c.fill(m("wood"), 45, 4, 55, 15);
  c.set_temperature(45, 13, 55, 15, 900.0f);
  c.fill(m("fire"), 44, 16, 56, 16);
}

struct Session {
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Project project;
  Context ctx;
  std::unique_ptr<ICellSim> cells;
  Session() {
    register_builtin_commands(reg);
    const EntityId id = scene.create("Cells");
    scene.find(id)->cells = CellWorld2D{};
    scene.find(id)->cells->width = 64;
    scene.find(id)->cells->height = 48;
    scene.find(id)->transform = Transform2D{{-1.0f, -2.0f}, 0.0f, {1, 1}, 0};
    std::string err;
    register_builtin_physics_backends();
    cells = make_cell_sim(id, *scene.find(id)->cells, {-1.0f, -2.0f}, 1.0 / 60.0, err);
    REQUIRE_MESSAGE(cells, err);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.project = &project;
    ctx.cells = cells.get();
    journal.bind(ctx);
  }
  Result call(const char* name, json p) { return reg.call(ctx, name, p, Author::Agent); }
};

}  // namespace

TEST_CASE("cells_sand_water_fire_hash_is_recorded") {
  std::uint64_t h[2]{};
  for (int run = 0; run < 2; ++run) {
    auto c = make_cells(128, 96);
    sand_water_fire(*c);
    for (int i = 0; i < 600; ++i) c->step(nullptr);
    h[run] = c->hash();
    const CellStats s = c->stats();
    CHECK(s.ticks == 600);
    CHECK(s.by_material.count("smoke") == 1);  // the wood burned
  }
  CHECK(h[0] == h[1]);
  std::printf("cells sand+water+fire hash (600 ticks): 0x%016llx\n", static_cast<unsigned long long>(h[0]));
  // Recorded on Linux x64, the same with GCC and Clang (2026-12-22, D3 Physics 00f9325). It changed with the new
  // materials of D3 Physics up to 996ee2c; the faster cells after that keep the bits.
  CHECK(h[0] == 0xd677be75b5abd606ull);
}

TEST_CASE("cells_commands_paint_read_stats_phases") {
  Session s;
  Result r = s.call("cells.info", json::object());
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["width"] == 64);
  CHECK(r.value["materials"].size() >= 10);

  r = s.call("cells.fill", json{{"material", "wall"}, {"from", {0, 0}}, {"to", {63, 1}}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["cells_set"] == 128);
  r = s.call("cells.paint", json{{"material", "sand"}, {"at", {20, 30}}, {"radius", 3}});
  REQUIRE(r.ok);
  CHECK(r.value["cells_set"].get<int>() > 20);
  // World meters: origin (-1, -2), cells of 5 cm -> cell (20, 30) is at (0.025, -0.475).
  r = s.call("cells.read", json{{"at", {0.025, -0.475}}, {"units", "m"}});
  REQUIRE(r.ok);
  CHECK(r.value["cell"] == json::array({20, 30}));
  CHECK(r.value["material"] == "sand");
  CHECK(r.value["temperature_k"].get<double>() == doctest::Approx(293.15).epsilon(1e-4));
  r = s.call("cells.read", json{{"at", {500, 500}}});
  CHECK(r.value["inside"] == false);
  r = s.call("cells.paint", json{{"material", "unobtainium"}, {"at", {1, 1}}});
  CHECK(r.error_code == "NotFound");

  // Sand falls onto the wall floor.
  REQUIRE(s.call("cells.step", json{{"ticks", 120}}).ok);
  r = s.call("cells.read", json{{"at", {20, 2}}});
  CHECK(r.value["material"] == "sand");
  r = s.call("cells.stats", json::object());
  REQUIRE(r.ok);
  CHECK(r.value["ticks"] == 120);
  CHECK(r.value["by_material"]["wall"] == 128);
  CHECK(r.value["powder"].get<int>() > 20);

  // Phases go through scene.set: saved in the component and undoable.
  r = s.call("cells.set_phases", json{{"movement", false}, {"ticks_per_step", 0}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(s.scene.find(s.cells->entity())->cells->movement == false);
  CHECK(s.cells->settings().ticks_per_step == 0);
  REQUIRE(s.call("cells.paint", json{{"material", "sand"}, {"at", {40, 40}}}).ok);
  s.cells->step(nullptr);  // paused: nothing happens
  CHECK(s.call("cells.read", json{{"at", {40, 40}}}).value["material"] == "sand");
  REQUIRE(s.call("cells.step", json{{"ticks", 30}}).ok);  // ticks, but movement is off
  CHECK(s.call("cells.read", json{{"at", {40, 40}}}).value["material"] == "sand");
  REQUIRE(s.journal.undo().ok);
  CHECK(s.scene.find(s.cells->entity())->cells->movement == true);

  // Temperature field; erase.
  r = s.call("cells.set_temperature", json{{"from", {0, 10}}, {"to", {5, 12}}, {"kelvin", 400}});
  CHECK(r.value["cells_set"] == 18);
  CHECK(s.call("cells.read", json{{"at", {3, 11}}}).value["temperature_k"].get<double>() == doctest::Approx(400.0));
  REQUIRE(s.call("cells.erase", json{{"at", {20, 2}}, {"radius", 1}}).ok);
  CHECK(s.call("cells.read", json{{"at", {20, 2}}}).value["material"] == "air");
}

TEST_CASE("cells_commands_without_a_cell_world_fail_cleanly") {
  Registry reg;
  register_builtin_commands(reg);
  Context ctx;
  ctx.registry = &reg;
  const Result r = reg.call(ctx, "cells.stats", json::object(), Author::Agent);
  CHECK(r.error_code == "NoCellWorld");
}

TEST_CASE("cells_refuse_hostile_sizes") {
  register_builtin_physics_backends();
  CellWorld2D c;
  c.width = c.height = 2048;  // 4 M cells: over the 1 M cap
  std::string err;
  CHECK(make_cell_sim(1, c, {0, 0}, 1.0 / 60.0, err) == nullptr);
  CHECK(err.find("1048576") != std::string::npos);
  c.width = c.height = 64;
  CHECK(make_cell_sim(1, c, {std::numeric_limits<float>::infinity(), 0}, 1.0 / 60.0, err) == nullptr);
  auto s = make_cells(16, 16);  // brushes far outside do nothing
  CHECK(s->paint(1, 100000000, -100000000, 256) == 0);
  CHECK(s->fill(1, -100000000, -100000000, 100000000, 100000000) == 256);
}

TEST_CASE("cells_image_follows_dirty_rectangles") {
  auto c = make_cells(32, 16);
  const int x = 0;
  const void* gpu_a = &x;
  const void* gpu_b = &c;
  CellRect r = c->take_image_dirty(gpu_a);  // a new consumer gets everything
  CHECK((r.x0 == 0 && r.y0 == 0 && r.x1 == 31 && r.y1 == 15));
  CHECK(c->take_image_dirty(gpu_a).empty());
  const int sand = c->find_material("sand");
  c->paint(sand, 5, 2, 1);  // cells (4..6, 1..3): image rows 16-1-3 .. 16-1-1
  r = c->take_image_dirty(gpu_a);
  CHECK(r.x0 == 4);
  CHECK(r.x1 == 6);
  CHECK(r.y0 == 12);
  CHECK(r.y1 == 14);
  // The image has the sand color there, air is transparent.
  const std::vector<std::uint8_t>& img = c->rgba();
  const std::size_t at = (std::size_t(16 - 1 - 2) * 32 + 5) * 4;
  CHECK(img[at + 3] == 255);
  CHECK(img[at + 0] == 0xD8);
  CHECK(img[3] == 0);
  // A second consumer starts with the whole image; the first one is not disturbed.
  CHECK(!c->take_image_dirty(gpu_b).empty());
  CHECK(c->take_image_dirty(gpu_a).empty());
  c->step(nullptr);  // the sand falls: both consumers see it
  CHECK(!c->take_image_dirty(gpu_a).empty());
  CHECK(!c->take_image_dirty(gpu_b).empty());
}

TEST_CASE("cells_hold_float_and_ignore_box2d") {
  // A heavy box rests on a wall floor made of cells; a light ball floats in cell water.
  Scene s;
  const EntityId box = s.create("Box");
  s.find(box)->transform = Transform2D{{1.0f, 1.0f}, 0.0f, {1, 1}, 0};
  s.find(box)->body = RigidBody2D{};
  s.find(box)->body->mass = 2000.0f * 0.16f;
  s.find(box)->collider = Collider2D{};
  s.find(box)->collider->half = {0.2f, 0.2f};
  const EntityId ball = s.create("Ball");
  s.find(ball)->transform = Transform2D{{4.0f, 1.2f}, 0.0f, {1, 1}, 0};
  s.find(ball)->body = RigidBody2D{};
  s.find(ball)->body->mass = 500.0f * 3.14159f * 0.04f;  // half as dense as water (per metre of depth)
  s.find(ball)->collider = Collider2D{};
  s.find(ball)->collider->shape = ColliderShape::Circle;
  s.find(ball)->collider->radius = 0.2f;

  // Cells: 5 m x 2 m at the origin; wall floor top at y = 0.5 m, water surface at 1.3 m.
  for (const char* backend : {"d3physics", "box2d"}) {
    CAPTURE(backend);
    auto p = make_backend(backend);
    std::string err;
    REQUIRE(p->build(s, err));
    auto cells = make_cells(100, 40, 0.05f);
    cells->fill(cells->find_material("wall"), 0, 0, 99, 9);
    cells->fill(cells->find_material("wall"), 60, 10, 61, 30);
    cells->fill(cells->find_material("water"), 62, 10, 99, 25);
    for (int i = 0; i < 240; ++i) {
      cells->step(p.get());
      p->step(1.0 / 60.0);
    }
    vec2 pos{}, vel{};
    float rot = 0;
    REQUIRE(p->body_state(box, pos, rot, vel));
    if (std::string(backend) == "d3physics") {
      CHECK(pos.y == doctest::Approx(0.7f).epsilon(0.03));  // resting on the cell floor
      CHECK(cells->stats().terrain_boxes > 0);
      REQUIRE(p->body_state(ball, pos, rot, vel));
      CHECK(pos.y > 1.0f);  // floats near the surface (1.3 m)
      CHECK(pos.y < 1.6f);
    } else {
      CHECK(pos.y < 0.0f);  // Box2D: no coupling, the box falls through the cells
      CHECK(cells->stats().terrain_boxes == 0);
    }
  }
}

TEST_CASE("d3extras_explain_joints_ropes_soft_wind") {
  Scene s;
  const EntityId floor = s.create("Floor");
  s.find(floor)->transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
  s.find(floor)->collider = Collider2D{};
  s.find(floor)->collider->half = {20.0f, 0.5f};
  const EntityId box = s.create("Box");
  s.find(box)->transform = Transform2D{{0.0f, 0.5f}, 0.0f, {1, 1}, 0};
  s.find(box)->body = RigidBody2D{};
  s.find(box)->collider = Collider2D{};
  const EntityId hanging = s.create("Hanging");
  s.find(hanging)->transform = Transform2D{{5.0f, 3.0f}, 0.0f, {1, 1}, 0};
  s.find(hanging)->body = RigidBody2D{};
  s.find(hanging)->collider = Collider2D{};
  s.find(hanging)->collider->half = {0.2f, 0.2f};
  const EntityId hook = s.create("Hook");
  s.find(hook)->transform = Transform2D{{5.0f, 5.0f}, 0.0f, {1, 1}, 0};
  s.find(hook)->collider = Collider2D{};
  s.find(hook)->collider->half = {0.1f, 0.1f};

  Registry reg;
  register_builtin_commands(reg);
  Journal journal{reg};
  auto p = make_backend("d3physics");
  std::string err;
  REQUIRE(p->build(s, err));
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &s;
  ctx.physics = p.get();
  journal.bind(ctx);
  const auto call = [&](const char* n, json j) { return reg.call(ctx, n, j, Author::Agent); };
  // A rope joint from the hook holds the hanging box 1 m below it.
  Result r = call("physics.joint_add", json{{"kind", "rope"}, {"a", hook}, {"b", hanging}, {"length", 1.0}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const int joint = r.value["joint"].get<int>();
  for (int i = 0; i < 60; ++i) p->step(1.0 / 60.0);

  r = call("physics.explain", json{{"a", box}, {"b", floor}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["touching"] == true);
  CHECK(!r.value["text"].get<std::string>().empty());
  r = call("physics.explain", json{{"a", hanging}, {"b", floor}});
  REQUIRE(r.ok);
  CHECK(r.value["touching"] == false);

  for (int i = 0; i < 180; ++i) p->step(1.0 / 60.0);
  vec2 pos{}, vel{};
  float rot = 0;
  REQUIRE(p->body_state(hanging, pos, rot, vel));
  CHECK(pos.y == doctest::Approx(4.0f).epsilon(0.03));
  // An edit that recreates the body keeps the joint (made again at the same anchor).
  s.find(hanging)->collider->friction = 0.3f;
  p->sync(s, {hanging});
  for (int i = 0; i < 120; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(hanging, pos, rot, vel));
  CHECK(pos.y > 3.5f);
  REQUIRE(call("physics.joint_remove", json{{"joint", joint}}).ok);
  for (int i = 0; i < 60; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(hanging, pos, rot, vel));
  CHECK(pos.y < 3.0f);  // falls once the joint is gone
  CHECK(call("physics.joint_remove", json{{"joint", joint}}).error_code == "NotFound");

  // A rope pinned at one end hangs down; a soft ball lands on the floor.
  r = call("physics.rope_add", json{{"from", {-5, 4}}, {"to", {-3, 4}}, {"segments", 10}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  r = call("physics.soft_add", json{{"shape", "ball"}, {"at", {-8, 2}}, {"radius", 0.4}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const std::uint64_t before = p->state_hash();
  for (int i = 0; i < 120; ++i) p->step(1.0 / 60.0);
  CHECK(p->state_hash() != before);
  std::vector<std::pair<vec2, vec2>> lines;
  p->extra_lines(lines);
  CHECK(lines.size() >= 10 + 24);
  float lowest = 1e9f;
  for (const auto& [a, b] : lines) lowest = std::min({lowest, a.y, b.y});
  CHECK(lowest < 2.5f);   // the free end of the rope swung down
  CHECK(lowest > -0.1f);  // the ball stays above the floor

  // Wind pushes a dynamic body sideways.
  r = call("physics.wind_set", json{{"velocity", {30, 0}}});
  REQUIRE(r.ok);
  CHECK(r.value["wind"]["on"] == true);
  REQUIRE(p->body_state(box, pos, rot, vel));
  const float x0 = pos.x;
  for (int i = 0; i < 60; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(box, pos, rot, vel));
  CHECK(pos.x > x0 + 0.05f);
  r = call("physics.extras", json::object());
  CHECK(r.value["ropes"] == 1);
  CHECK(r.value["soft_bodies"] == 1);
  REQUIRE(call("physics.extras_clear", json::object()).ok);
  lines.clear();
  p->extra_lines(lines);
  CHECK(lines.empty());

  // Box2D does not have them: a clear error, not a crash.
  auto b2 = make_backend("box2d");
  REQUIRE(b2->build(s, err));
  ctx.physics = b2.get();
  CHECK(call("physics.rope_add", json{{"from", {0, 0}}, {"to", {1, 0}}}).error_code == "Unsupported");
  CHECK(call("physics.explain", json{{"a", box}, {"b", floor}}).error_code == "Unsupported");
}

TEST_CASE("d3extras_ropes_and_wind_are_deterministic") {
  std::uint64_t h[2]{};
  for (int run = 0; run < 2; ++run) {
    Scene s;
    const EntityId floor = s.create("Floor");
    s.find(floor)->transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
    s.find(floor)->collider = Collider2D{};
    s.find(floor)->collider->half = {20.0f, 0.5f};
    auto p = make_backend("d3physics");
    std::string err;
    REQUIRE(p->build(s, err));
    REQUIRE(p->extra("rope_add", json{{"from", {-2, 3}}, {"to", {2, 3}}, {"segments", 20}}).ok);
    REQUIRE(p->extra("soft_add", json{{"shape", "sheet"}, {"at", {-1, 5}}}).ok);
    REQUIRE(p->extra("wind_set", json{{"velocity", {4, 0}}, {"gust", 2}}).ok);
    for (int i = 0; i < 300; ++i) p->step(1.0 / 60.0);
    h[run] = p->state_hash();
  }
  CHECK(h[0] == h[1]);
}

TEST_CASE("perf_cells_and_bodies") {
  // Not a pass/fail limit: the numbers for docs/perf/2026-12-09-physics.md.
  using clk = std::chrono::steady_clock;
  auto c = make_cells(512, 288, 0.03125f);
  const auto m = [&](const char* n) { return c->find_material(n); };
  c->fill(m("wall"), 0, 0, 511, 7);
  c->fill(m("sand"), 20, 8, 200, 120);
  c->fill(m("wall"), 240, 8, 243, 120);
  c->fill(m("wall"), 460, 8, 463, 120);
  c->fill(m("water"), 244, 8, 459, 100);
  c->fill(m("wood"), 205, 8, 235, 60);
  c->set_temperature(205, 58, 235, 60, 900.0f);
  c->fill(m("oil"), 470, 8, 505, 40);
  for (int i = 0; i < 30; ++i) c->step(nullptr);  // warm-up
  const int kTicks = 240;
  auto t0 = clk::now();
  for (int i = 0; i < kTicks; ++i) c->step(nullptr);
  const double cells_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count() / kTicks;
  std::printf("cells 512x288 (sand, water, burning wood, oil): %.3f ms per tick (60 Hz budget 16.7 ms)\n", cells_ms);
  // The full image (as the first upload would) and a typical dirty-rectangle refresh.
  int x = 0;
  t0 = clk::now();
  const CellRect full = c->take_image_dirty(&x);
  c->step(nullptr);
  const CellRect part = c->take_image_dirty(&x);
  std::printf("dirty rectangle after one tick: %dx%d of 512x288\n", part.x1 - part.x0 + 1, part.y1 - part.y0 + 1);
  CHECK(!full.empty());

  Scene s;
  const EntityId floor = s.create("Floor");
  s.find(floor)->transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
  s.find(floor)->collider = Collider2D{};
  s.find(floor)->collider->half = {60.0f, 0.5f};
  for (int i = 0; i < 1000; ++i) {
    const EntityId id = s.create("B" + std::to_string(i));
    Entity& e = *s.find(id);
    e.transform = Transform2D{{-50.0f + 2.5f * float(i % 40), 1.0f + 1.2f * float(i / 40)}, 0.1f * float(i % 7), {1, 1}, 0};
    e.body = RigidBody2D{};
    e.collider = Collider2D{};
    if (i % 3 == 0) {
      e.collider->shape = ColliderShape::Circle;
      e.collider->radius = 0.4f;
    } else {
      e.collider->half = {0.45f, 0.35f};
    }
  }
  for (const char* backend : {"d3physics", "box2d"}) {
    auto p = make_backend(backend);
    std::string err;
    REQUIRE(p->build(s, err));
    t0 = clk::now();
    for (int i = 0; i < 300; ++i) p->step(1.0 / 60.0);
    const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count() / 300.0;
    std::printf("%-10s 1000 bodies falling into a pile, 300 steps: %.3f ms per step\n", backend, ms);
  }
}

// Optimization "light" (tile sleep) gives the same bits as "off"; the thread count never matters.
TEST_CASE("cells_light_optimization_and_threads_are_exact") {
  std::uint64_t h[3]{};
  const int perf[3][2] = {{1, 0}, {0, 1}, {4, 1}};  // {threads, optimization}
  for (int k = 0; k < 3; ++k) {
    auto c = make_cells(128, 96);
    c->set_performance(perf[k][0], perf[k][1]);
    CHECK(c->optimization() == perf[k][1]);
    sand_water_fire(*c);
    for (int i = 0; i < 300; ++i) c->step(nullptr);
    h[k] = c->hash();
  }
  CHECK(h[0] == h[1]);
  CHECK(h[1] == h[2]);
  auto ultra = make_cells(128, 96);  // runs; may differ a little
  ultra->set_performance(0, 4);
  sand_water_fire(*ultra);
  for (int i = 0; i < 300; ++i) ultra->step(nullptr);
  CHECK(ultra->stats().ticks == 300);
}

TEST_CASE("cells_machines_humidity_pressure_presets_and_optimization_commands") {
  Session s;
  REQUIRE(s.call("cells.fill", json{{"material", "wall"}, {"from", {0, 0}}, {"to", {63, 1}}}).ok);
  // A conveyor drawn to the right faces right; then turned up.
  Result r = s.call("cells.paint_stroke", json{{"material", "conveyor"}, {"from", {5, 10}}, {"to", {20, 10}}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["cells_set"].get<int>() >= 16);
  r = s.call("cells.read", json{{"at", {10, 10}}});
  CHECK(r.value["material"] == "conveyor");
  CHECK(r.value["direction"] == "right");
  REQUIRE(s.call("cells.set_direction", json{{"from", {5, 10}}, {"to", {20, 10}}, {"direction", "up"}}).ok);
  CHECK(s.call("cells.read", json{{"at", {10, 10}}}).value["direction"] == "up");
  r = s.call("cells.set_slowness", json{{"from", {10, 10}}, {"slowness", 3}});
  REQUIRE(r.ok);
  CHECK(r.value["cells_set"] == 1);
  r = s.call("cells.set_control", json{{"channel", 2}, {"value", 0.75}});
  REQUIRE(r.ok);
  CHECK(r.value["value"].get<double>() == doctest::Approx(0.75));
  // Humidity and gas pressure.
  REQUIRE(s.call("cells.fill", json{{"material", "sand"}, {"from", {30, 2}}, {"to", {33, 4}}}).ok);
  REQUIRE(s.call("cells.set_humidity", json{{"from", {30, 2}}, {"to", {33, 4}}, {"humidity", 0.5}}).ok);
  CHECK(s.call("cells.read", json{{"at", {31, 3}}}).value["humidity"].get<double>() == doctest::Approx(0.5));
  r = s.call("cells.set_pressure", json{{"from", {40, 30}}, {"to", {41, 31}}, {"atm", 2.0}});
  REQUIRE(r.ok);
  CHECK(r.value["cells_set"] == 4);
  CHECK(s.call("cells.read", json{{"at", {40, 30}}}).value["pressure_atm"].get<double>() == doctest::Approx(2.0).epsilon(0.01));
  // Presets: listed, and building one resizes the component (saved, undoable).
  r = s.call("cells.info", json::object());
  REQUIRE(r.ok);
  CHECK(r.value["presets"].size() >= 2);
  CHECK(r.value["phases"]["machines"] == true);
  r = s.call("cells.build_preset", json{{"preset", "small-reactor"}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const CellWorld2D& comp = *s.scene.find(s.cells->entity())->cells;
  CHECK(comp.width == s.cells->width());
  CHECK(comp.height == s.cells->height());
  CHECK(s.cells->settings() == comp);  // no rebuild at the next sync
  CHECK(s.cells->stats().by_material.count("uranium") == 1);
  for (int i = 0; i < 30; ++i) s.cells->step(nullptr);
  CHECK(s.call("cells.build_preset", json{{"preset", "nope"}}).error_code == "InvalidParams");
  // Optimization: a project setting, undoable, saved with the project.
  r = s.call("cells.set_optimization", json{{"optimization", "strong"}, {"threads", 2}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["exact"] == false);
  CHECK(r.value["note"].get<std::string>().find("может немного влиять на поведение") != std::string::npos);
  CHECK(s.cells->optimization() == 3);
  CHECK(s.project.cells_threads == 2);
  REQUIRE(s.journal.undo().ok);
  CHECK(s.project.cells_optimization == 1);
  CHECK(s.cells->optimization() == 1);
  REQUIRE(s.call("cells.set_optimization", json{{"optimization", "medium"}}).ok);
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("kinex_cells_opt_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  s.project.dir = dir;
  std::string err;
  REQUIRE_MESSAGE(save_project_file(s.project, err), err);
  Project back;
  REQUIRE_MESSAGE(load_project_file(dir, back, err), err);
  CHECK(back.cells_optimization == 2);
  CHECK(back.cells_threads == 0);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

// The humidity phase is wired: water soaks into the sand next to it only while it is on.
TEST_CASE("cells_humidity_phase_follows_the_component") {
  float wet[2]{};
  for (int on = 0; on < 2; ++on) {
    auto c = make_cells(32, 16);
    CellWorld2D s = c->settings();
    s.humidity = on == 1;
    c->apply_settings(s);
    c->fill(c->find_material("wall"), 0, 0, 31, 1);
    c->fill(c->find_material("sand"), 0, 2, 15, 6);
    c->fill(c->find_material("water"), 16, 2, 31, 6);
    for (int i = 0; i < 240; ++i) c->step(nullptr);
    for (int y = 2; y <= 6; ++y)
      for (int x = 0; x <= 15; ++x) wet[on] += c->probe(x, y).humidity;
  }
  CHECK(wet[0] == 0.0f);
  CHECK(wet[1] > 0.0f);
}

// Bodies push cells aside: a heavy crate dropped into water takes the water's place.
TEST_CASE("cells_bodies_displace_water") {
  Scene s;
  const EntityId box = s.create("Box");
  s.find(box)->transform = Transform2D{{4.0f, 1.6f}, 0.0f, {1, 1}, 0};
  s.find(box)->body = RigidBody2D{};
  s.find(box)->body->mass = 3000.0f * 0.36f;  // 3x as dense as water: sinks
  s.find(box)->collider = Collider2D{};
  s.find(box)->collider->half = {0.3f, 0.3f};
  auto p = make_backend("d3physics");
  std::string err;
  REQUIRE(p->build(s, err));
  auto cells = make_cells(100, 40, 0.05f);
  const int water = cells->find_material("water");
  cells->fill(cells->find_material("wall"), 0, 0, 99, 9);
  cells->fill(water, 62, 10, 99, 25);
  const int before = cells->stats().by_material.at("water");
  for (int i = 0; i < 240; ++i) {
    cells->step(p.get());
    p->step(1.0 / 60.0);
  }
  vec2 pos{}, vel{};
  float rot = 0;
  REQUIRE(p->body_state(box, pos, rot, vel));
  CHECK(pos.y < 1.2f);  // sank into the pool
  int x = 0, y = 0;
  cells->cell_at(pos, x, y);
  CHECK(cells->probe(x, y).material != water);  // the water left the crate's place
  CHECK(cells->stats().by_material.at("water") == before);  // ... and went somewhere else
}

#if defined(KINEX_TEST_RUNTIME)
TEST_CASE("cells_move_uncouple_remove_keep_the_body_world") {
  const std::filesystem::path dir = std::filesystem::path(KINEX_SOURCE_DIR) / "templates" / "sandbox";
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(dir, err), err);
  for (int i = 0; i < 60; ++i) world.step();
  REQUIRE(world.sim_cells() != nullptr);
  const EntityId cells_id = world.sim_cells()->entity();
  std::uint64_t gen0 = 0, gen = 0;
  REQUIRE(d3_world_of(&world.physics(), &gen0) != nullptr);
  const auto call = [&](json p) {
    const Result r = world.registry().call(world.context(), "scene.set", p, Author::Agent);
    REQUIRE_MESSAGE(r.ok, r.error_text);
  };
  // Moved: the terrain follows, the body world is the same world.
  const vec2 at = world.scene().world_transform(cells_id).pos;
  call(json{{"id", cells_id}, {"components", {{"Transform2D", {{"pos", {at.x + 0.25f, at.y}}}}}}});
  for (int i = 0; i < 10; ++i) world.step();
  d3_world_of(&world.physics(), &gen);
  CHECK(gen == gen0);
  CHECK(world.sim_cells()->origin().x == doctest::Approx(at.x + 0.25f));
  CHECK(world.sim_cells()->stats().terrain_boxes > 0);
  // Coupling off: the terrain leaves, no restart.
  call(json{{"id", cells_id}, {"components", {{"CellWorld2D", {{"couple_bodies", false}}}}}});
  world.step();
  d3_world_of(&world.physics(), &gen);
  CHECK(gen == gen0);
  CHECK(world.sim_cells()->stats().terrain_boxes == 0);
  // Removed: still the same body world.
  call(json{{"id", cells_id}, {"components", {{"CellWorld2D", nullptr}}}});
  world.step();
  d3_world_of(&world.physics(), &gen);
  CHECK(gen == gen0);
  CHECK(world.sim_cells() == nullptr);
}

TEST_CASE("cells_changes_reach_luau_and_javascript") {
  const std::filesystem::path dir = std::filesystem::path(KINEX_SOURCE_DIR) / "templates" / "sandbox";
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(dir, err), err);
  REQUIRE(world.sim_cells() != nullptr);
  REQUIRE(world.scripts().run_string(1, "Js", "watch.js", R"JS(
globalThis.n = 0;
kinex.CellChanged.connect((x, y, from, to) => { if (n++ === 0) kinex.scene.set({ id: 1, name: `js ${from}->${to}` }); });
)JS"));
  REQUIRE(world.scripts().run_string(2, "Luau", "watch.luau", R"LUA(
local n = 0
kinex.CellChanged:Connect(function(x, y, from, to)
  n += 1
  if n == 1 then kinex.scene.set({ id = 2, name = "luau " .. from .. "->" .. to }) end
end)
)LUA"));
  const int w = world.sim_cells()->width(), h = world.sim_cells()->height();
  const Result r = world.registry().call(world.context(), "cells.set_focus",
                                         json{{"from", {0, 0}}, {"to", {w - 1, h - 1}}}, Author::Agent);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  for (int i = 0; i < 120; ++i) world.step();  // the wood burns
  CHECK(world.scripts().errors().empty());
  CHECK(world.scene().find(1)->name.rfind("js ", 0) == 0);
  CHECK(world.scene().find(2)->name.rfind("luau ", 0) == 0);
  CHECK(find_script_event("CellChanged") != nullptr);
}

TEST_CASE("cells_sandbox_template_runs_and_draws") {
  const std::filesystem::path dir = std::filesystem::path(KINEX_SOURCE_DIR) / "templates" / "sandbox";
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(dir, err), err);
  REQUIRE(world.sim_cells() != nullptr);
  CHECK(std::string(world.physics().backend_name()) == "d3physics");
  for (int i = 0; i < 120; ++i) world.step();
  CHECK(world.scripts().errors().empty());
  const CellStats st = world.sim_cells()->stats();
  CHECK(st.ticks == 120);
  CHECK(st.by_material.at("sand") > 1000);
  CHECK(st.terrain_boxes > 0);
  // The crate came to rest on the sand heap (not through it to the floor at y = -4).
  const Entity* crate = world.scene().find(3);
  REQUIRE(crate);
  CHECK(crate->transform->pos.y > -3.0f);

  ShotOptions opt;
  opt.steps = 60;
  opt.width = 320;
  opt.height = 180;
  opt.light = "raypath";
  ShotResult shot;
  if (!render_shot(dir, opt, shot, err)) {
    MESSAGE("no GPU for the shot: " << err);
    return;
  }
  int sandy = 0, watery = 0;
  for (std::size_t i = 0; i + 3 < shot.rgba.size(); i += 4) {
    const int r = shot.rgba[i], g = shot.rgba[i + 1], b = shot.rgba[i + 2];
    if (r > 150 && g > 120 && b < 150 && r > b + 40) ++sandy;
    if (b > 150 && r < 90) ++watery;
  }
  CHECK(sandy > 500);
  CHECK(watery > 500);
}
#endif
