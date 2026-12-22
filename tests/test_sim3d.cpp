// The 3D world inside a running simulation (Sim: 2D physics, 3D physics, scripts, sound; no
// renderer), on the template templates/3d-playground, and the 3D part of playtest reports.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "physics3d/physics3d.h"
#include "runtime/report3d.h"
#include "runtime/sim.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

using namespace d3;
using nlohmann::json;

namespace {

constexpr double kDt = 1.0 / 60.0;
const std::filesystem::path kPlayground = std::filesystem::path(KINEX_SOURCE_DIR) / "templates" / "3d-playground";

struct Game {
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Project project;
  Context ctx;
  Sim sim;
  explicit Game(const std::filesystem::path& dir) {
    register_builtin_commands(reg);
    std::string err;
    REQUIRE_MESSAGE(load_project_file(dir, project, err), err);
    SceneIoError io;
    REQUIRE_MESSAGE(load_scene_folder(dir / project.main_scene, scene, io), io.text());
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.project = &project;
    journal.bind(ctx);
  }
  ~Game() { sim.detach(); }
  void start() {
    std::string err;
    REQUIRE_MESSAGE(sim.attach(ctx, err), err);
  }
  EntityId id(const char* name) const {
    for (const auto& [id, e] : scene.entities())
      if (e.name == name) return id;
    FAIL("no entity " << name);
    return kNoEntity;
  }
  vec3 at(const char* name) const { return scene.world_transform3(id(name)).pos; }
  json ok(const char* name, json p = json::object()) {
    const Result r = reg.call(ctx, name, p, Author::Agent);
    REQUIRE_MESSAGE(r.ok, name << ": " << r.error_text);
    return r.value;
  }
};

}  // namespace

TEST_CASE("sim3d_playground_runs_headless") {
  Game g(kPlayground);
  g.start();
  REQUIRE(g.sim.physics3d());
  CHECK(g.ctx.physics3d == g.sim.physics3d());
  for (const auto& e : g.sim.scripts().errors()) FAIL_CHECK(e.text());
  double worst = 0, sum = 0;
  float top = 0;
  double raft = 0;
  std::set<std::pair<EntityId, EntityId>> met;
  for (int i = 0; i < 600; ++i) {
    for (const Contact2& c : g.sim.step(kDt)) met.insert(std::minmax(c.a, c.b));
    worst = std::max(worst, g.sim.last_timing().physics3d_ms);
    sum += g.sim.last_timing().physics3d_ms;
    top = std::max(top, g.at("Player").y);
    if (i >= 300) raft += double(g.at("Raft").y) / 300;
  }
  for (const auto& e : g.sim.scripts().errors()) FAIL_CHECK(e.text());
  std::printf("3d-playground: 10 s, 3D physics %.2f ms a step on average, worst %.1f ms\n", sum / 600, worst);

  // the car went through the wall and stands behind it
  const json extras = g.ok("physics3d.extras");
  CHECK(extras["breakables"][0]["whole"] == false);
  CHECK(extras["breakables"][0]["loose_pieces"].get<int>() > 5);
  CHECK(g.at("Car").z > 3.0f);
  CHECK(std::fabs(extras["vehicles"][0]["speed"].get<double>()) < 0.5);
  // what the wheels drove over was not thrown away like a bullet
  for (const Shape3& piece : g.sim.physics3d()->shapes())
    if (piece.piece) CHECK(std::hypot(piece.pos.x, piece.pos.z) < 60.0f);
  CHECK(met.count(std::minmax(g.id("Car"), g.id("Wall"))) == 1);
  // the character jumped, walked through the zone, and the zone's script saw it
  CHECK(top == doctest::Approx(1.1).epsilon(0.1));
  CHECK(g.at("Player").z > 5.0f);
  const auto& tags = g.scene.find(g.id("Zone"))->tags;
  CHECK(std::count(tags.begin(), tags.end(), "entered:Player") == 1);
  // the raft bobs on its own waves around where it floats: density 300 in water of 1000, 0.3 m high
  CAPTURE(raft);
  CHECK(std::fabs(raft - (0.8 + 0.15 - 0.09)) < 0.04);
  CHECK(std::fabs(g.at("Raft").y - 0.86f) < 0.15f);
  // the door is open by one radian
  const vec4 door = g.scene.world_transform3(g.id("Door")).rot;
  CHECK(2 * std::atan2(double(std::fabs(door.y)), double(std::fabs(door.w))) == doctest::Approx(1.0).epsilon(0.05));
  // crates stand as they were stacked; the barrow of two balls lies on the floor
  CHECK(g.at("Crate 6").y == doctest::Approx(2.5).epsilon(0.02));
  CHECK(g.at("Barrow").y == doctest::Approx(0.3).epsilon(0.05));
  // what a renderer would draw
  std::vector<Surface3> bent;
  g.sim.physics3d()->surfaces(bent);
  CHECK(bent.size() == 2);  // flag, water
  std::map<Shape3::Kind, int> kinds;
  for (const Shape3& s : g.sim.physics3d()->shapes()) {
    ++kinds[s.kind];
    Mesh3 m;
    if (s.handle >= 0) CHECK(g.sim.physics3d()->shape_mesh(s.handle, m));
  }
  CHECK(kinds[Shape3::Cylinder] == 4);
  CHECK(kinds[Shape3::HeightField] == 1);
  CHECK(kinds[Shape3::Capsule] == 1);

  g.sim.detach();
  CHECK(g.ctx.physics3d == nullptr);
}

TEST_CASE("sim3d_project_create_copies_the_template") {
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / "kinex_test_sim3d_create";
  fs::remove_all(root);
  fs::create_directories(root);
  {
    Game g(kPlayground);
    g.ctx.fs_root = root;
    g.ctx.templates_root = kPlayground.parent_path();
    g.ok("project.create", {{"path", "game"}, {"template", "3d-playground"}, {"name", "Mine"}});
    CHECK(g.project.name == "Mine");
    CHECK(fs::is_regular_file(root / "game" / "scripts" / "director.js"));
    g.start();
    for (int i = 0; i < 30; ++i) g.sim.step(kDt);
    CHECK(g.sim.scripts().errors().empty());
    CHECK(g.sim.physics3d()->body_count() > 15);
    CHECK(g.at("Car").z > -30.0f);
  }
  fs::remove_all(root);
}

TEST_CASE("sim3d_two_runs_give_the_same_bits") {
  std::uint64_t h[2]{};
  std::string scenes[2];
  for (int run = 0; run < 2; ++run) {
    Game g(kPlayground);
    g.start();
    for (int i = 0; i < 300; ++i) g.sim.step(kDt);
    h[run] = g.sim.physics3d()->state_hash();
    for (const auto& [id, e] : g.scene.entities()) scenes[run] += entity_to_json(e).dump();
  }
  CHECK(h[0] == h[1]);
  CHECK(scenes[0] == scenes[1]);
}

TEST_CASE("sim3d_prediction_is_what_happens_next") {
  Game g(kPlayground);
  g.start();
  for (int i = 0; i < 100; ++i) g.sim.step(kDt);
  // scripts do not run in a prediction: compare where they change nothing meanwhile
  g.ok("physics3d.character_move", {{"id", g.id("Player")}, {"jump", false}});
  const Scene copy = g.scene;
  Prediction3 ahead(g.sim.physics3d(), copy, "");
  REQUIRE(ahead.active());
  const std::uint64_t before = g.sim.physics3d()->state_hash();
  for (int i = 0; i < 15; ++i) ahead.step(kDt);
  ahead.mark();
  CHECK(g.sim.physics3d()->state_hash() == before);
  for (int i = 0; i < 15; ++i) g.sim.step(kDt);
  const Report3 r = ahead.result(copy, 64);
  CHECK(r.bodies.size() == 11);  // car, player, 6 crates, raft, door, barrow
  for (const json& b : r.bodies) {
    CAPTURE(b.dump());
    if (b["name"] == "Player") continue;  // its script moves it
    const vec3 now = g.scene.world_transform3(b["id"].get<EntityId>()).pos;
    CHECK(b["end"][0].get<double>() == doctest::Approx(now.x).epsilon(0.001));
    CHECK(b["end"][2].get<double>() == doctest::Approx(now.z).epsilon(0.001));
    CHECK(b["path"].size() == 2);
  }
  CHECK(r.text.find("'Car' (3D)") != std::string::npos);

  const Report3 live = report_moving3(*g.sim.physics3d(), g.scene, 4);
  CHECK(live.bodies.size() == 4);  // the limit
  CHECK(live.text.find("3D bodies: 11 movable") != std::string::npos);
  // without a running world: the scene at rest
  Prediction3 rest(nullptr, copy, "");
  CHECK(rest.active());
}

TEST_CASE("sim3d_edits_and_undo_while_it_runs") {
  Game g(kPlayground);
  g.start();
  for (int i = 0; i < 30; ++i) g.sim.step(kDt);
  const EntityId crate = g.id("Crate 6");
  g.ok("scene.set", {{"id", crate}, {"components", {{"Transform3D", {{"pos", {-8, 8, 0}}}}}}});
  for (int i = 0; i < 20; ++i) g.sim.step(kDt);
  CHECK(g.at("Crate 6").y < 7.8f);
  CHECK(g.at("Crate 6").y > 6.5f);
  g.ok("scene.delete_entity", {{"id", crate}});
  g.sim.step(kDt);
  BodyState3 s;
  CHECK_FALSE(g.sim.physics3d()->body_state(crate, s));
  g.ok("journal.undo");
  g.sim.step(kDt);
  CHECK(g.sim.physics3d()->body_state(crate, s));
  CHECK(g.ok("scene.get", {{"id", crate}}).dump().find("world3d") != std::string::npos);
}

TEST_CASE("sim3d_a_2d_project_pays_nothing_and_changes_nothing") {
  Game g(std::filesystem::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty");
  g.start();
  double ms = 0;
  for (int i = 0; i < 120; ++i) {
    g.sim.step(kDt);
    ms += g.sim.last_timing().physics3d_ms;
  }
  CHECK(ms / 120 < 0.05);
  REQUIRE(g.sim.physics3d());
  CHECK(g.sim.physics3d()->body_count() == 0);
  for (const auto& [id, e] : g.scene.entities()) CHECK_FALSE(e.transform3);
  CHECK_FALSE(Prediction3(g.sim.physics3d(), g.scene, "").active());
  CHECK(report_moving3(*g.sim.physics3d(), g.scene, 8).text.empty());
}

TEST_CASE("sim3d_unknown_backend_is_an_error_with_the_list") {
  Game g(kPlayground);
  g.project.physics3d_backend = "nope";
  std::string err;
  CHECK_FALSE(g.sim.attach(g.ctx, err));
  CHECK(err.find("d3physics") != std::string::npos);
  CHECK(g.ctx.physics3d == nullptr);
}
