// 3D components (Transform3D, RigidBody3D, Collider3D): JSON, files, the world transform.
// 2D entities must not notice that they exist.
#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <limits>
#include <string>

#include "core/quat.h"
#include "core/rng.h"
#include "scene/components.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

using namespace d3;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_test3d_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

// Turn by `angle` about a unit axis; the test may use std::sin, the engine may not.
vec4 turn(vec3 axis, double angle) {
  const double s = std::sin(0.5 * angle);
  return {float(axis.x * s), float(axis.y * s), float(axis.z * s), float(std::cos(0.5 * angle))};
}

void check_near(vec3 a, vec3 b, double tolerance = 1e-5) {
  CHECK(std::fabs(a.x - b.x) < tolerance);
  CHECK(std::fabs(a.y - b.y) < tolerance);
  CHECK(std::fabs(a.z - b.z) < tolerance);
}

constexpr double kPi = 3.14159265358979;

}  // namespace

TEST_CASE("scene3d_quaternions_turn_like_the_right_hand") {
  // A quarter turn about Y takes Z to X; about X takes Y to Z; about Z takes X to Y.
  check_near(quat_rotate(turn({0, 1, 0}, kPi / 2), {0, 0, 1}), {1, 0, 0});
  check_near(quat_rotate(turn({1, 0, 0}, kPi / 2), {0, 1, 0}), {0, 0, 1});
  check_near(quat_rotate(turn({0, 0, 1}, kPi / 2), {1, 0, 0}), {0, 1, 0});
  // mul(a, b) = first b, then a.
  const vec4 a = turn({0, 1, 0}, 0.7), b = turn({1, 0, 0}, -1.1);
  const vec3 v{0.3f, -2.0f, 1.5f};
  check_near(quat_rotate(quat_mul(a, b), v), quat_rotate(a, quat_rotate(b, v)));
  check_near(quat_rotate(quat_conj(a), quat_rotate(a, v)), v);
  CHECK(quat_normalize({0, 0, 0, 0}) == vec4{0, 0, 0, 1});
  CHECK(quat_normalize({0, 0, 0, 5}) == vec4{0, 0, 0, 1});
}

TEST_CASE("scene3d_world_transform_composes_through_parents") {
  Scene s;
  const EntityId root = s.create("Root"), folder = s.create("Folder", root), leaf = s.create("Leaf", folder);
  s.find(root)->transform3 = Transform3D{{10, 0, 0}, turn({0, 1, 0}, kPi / 2), {2, 2, 2}};
  // `folder` has no Transform3D: identity.
  s.find(leaf)->transform3 = Transform3D{{0, 1, 3}, turn({0, 1, 0}, kPi / 2), {1, 3, 1}};
  const Transform3D w = s.world_transform3(leaf);
  check_near(w.pos, {16, 2, 0});  // (0,1,3) * 2, Z turned to X
  check_near(quat_rotate(w.rot, {0, 0, 1}), {0, 0, -1});  // two quarter turns
  check_near(w.scale, {2, 6, 2});
  CHECK(s.world_transform3(folder) == s.world_transform3(root));
  // Not normalized in the file: normalized on use. The 2D transform is not involved.
  s.find(root)->transform3->rot = {0, 0, 0, 4};
  CHECK(s.world_transform3(root).rot == vec4{0, 0, 0, 1});
  CHECK(s.world_transform(leaf).pos == vec2{0, 0});
}

TEST_CASE("scene3d_components_roundtrip_and_validate") {
  Entity e;
  std::string err;
  const json in = json::parse(R"({
    "Transform3D": {"pos": [1, 2.5, -3], "rot": [0, 0.6, 0, 0.8], "scale": [1, 2, 1]},
    "RigidBody3D": {"type": "kinematic", "mass": 12.5, "velocity": [0, 0, 1.25], "angular_velocity": [0.1, 0, 0]},
    "Collider3D": {"shape": "mesh", "points": [[0, 0, 0], [1, 0, 0], [0, 0, 1]], "indices": [0, 2, 1]}})");
  REQUIRE_MESSAGE(apply_components_json(e, in, err), err);
  CHECK(e.transform3->rot == vec4{0, 0.6f, 0, 0.8f});
  CHECK(e.body3->type == BodyType::Kinematic);
  CHECK(e.collider3->shape == ColliderShape3::Mesh);
  CHECK(e.collider3->indices == std::vector<int>{0, 2, 1});
  CHECK_FALSE(e.transform);
  CHECK_FALSE(e.body);

  Entity back;
  REQUIRE(apply_components_json(back, components_to_json(e), err));
  CHECK(*back.transform3 == *e.transform3);
  CHECK(*back.body3 == *e.body3);
  CHECK(*back.collider3 == *e.collider3);

  for (const char* bad : {R"({"Collider3D": {"shape": "torus"}})", R"({"Collider3D": {"indices": [-1]}})",
                          R"({"Collider3D": {"indices": [0.5]}})", R"({"Collider3D": {"points": [[0, 0]]}})",
                          R"({"Transform3D": {"rot": [0, 0, 1]}})", R"({"RigidBody3D": {"mass": -1}})",
                          R"({"Collider3D": {"heights": ["a"]}})", R"({"Transform3D": {"rotation": 1}})"}) {
    CAPTURE(bad);
    CHECK_FALSE(apply_components_json(back, json::parse(bad), err));
    CHECK(*back.collider3 == *e.collider3);  // unchanged on error
  }
}

TEST_CASE("scene3d_entities_without_3d_write_no_3d") {
  Entity e;
  e.transform = Transform2D{};
  e.body = RigidBody2D{};
  e.collider = Collider2D{};
  const std::string text = components_to_json(e).dump();
  CHECK(text.find("3D") == std::string::npos);
  CHECK(text.find("\"rot\":0.0") != std::string::npos);
}

TEST_CASE("scene3d_largest_colliders_fit_an_entity_file") {
  // The limits in components.h promise that a full mesh and a full height field can be saved and read back.
  Rng rng(7);
  auto wild = [&] { return (rng.next_float() - 0.5f) * 1999.0f; };  // long numbers: the worst case
  Scene s;
  const EntityId mesh = s.create("Mesh"), field = s.create("Field");
  Collider3D m;
  m.shape = ColliderShape3::Mesh;
  for (std::size_t i = 0; i < kMaxPoints3D; ++i) {
    vec3 p;
    p.x = wild();
    p.y = wild();
    p.z = wild();
    m.points.push_back(p);
  }
  for (std::size_t i = 0; i < kMaxIndices3D; ++i) m.indices.push_back(1000 + int(i % (kMaxPoints3D - 1000)));
  Collider3D f;
  f.shape = ColliderShape3::HeightField;
  f.columns = f.rows = 128;
  for (std::size_t i = 0; i < kMaxHeights3D; ++i) f.heights.push_back(wild());
  s.find(mesh)->collider3 = m;
  s.find(field)->collider3 = f;

  TempDir dir;
  std::string err;
  REQUIRE_MESSAGE(save_scene_folder(s, dir.path / "scene", err), err);
  Scene back;
  SceneIoError io;
  REQUIRE(load_scene_folder(dir.path / "scene", back, io));
  REQUIRE(back.find(mesh));
  REQUIRE(back.find(field));
  CHECK(*back.find(mesh)->collider3 == m);  // exact: shortest round-trip numbers
  CHECK(*back.find(field)->collider3 == f);

  json too_many = json::array();
  for (std::size_t i = 0; i <= kMaxHeights3D; ++i) too_many.push_back(0);
  Entity e;
  CHECK_FALSE(apply_components_json(e, json{{"Collider3D", {{"heights", too_many}}}}, err));
}
