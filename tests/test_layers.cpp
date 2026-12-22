// 2D+ layers in the scene: layer.* / scene.set_lighting / light2p.* commands,
// layers.json, and the scene -> layer stack bridge (spec 4.15).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <random>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "light2p/scene_bridge.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

using nlohmann::json;
using namespace d3;
namespace fs = std::filesystem;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() / ("kinex_layers_" + std::to_string(std::random_device{}()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

struct Session {
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Project project;
  Context ctx;
  Session() {
    register_builtin_commands(reg);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.project = &project;
    journal.bind(ctx);
  }
  Result call(const char* name, json params = json::object()) { return reg.call(ctx, name, params, Author::Agent); }
  // A sprite entity on a layer; returns its id.
  EntityId sprite(const char* name, int layer, json pos, json size, json extra = json::object()) {
    json comps{{"Transform2D", {{"pos", pos}, {"layer", layer}}}, {"Sprite", {{"size", size}}}};
    comps.update(extra);
    const Result r = call("scene.create_entity", json{{"name", name}, {"components", comps}});
    REQUIRE_MESSAGE(r.ok, r.error_text);
    return r.value["id"].get<EntityId>();
  }
};

// The owner's example, built the way an agent would: with commands.
void build_building(Session& s) {
  REQUIRE(s.call("layer.set", json{{"index", 0}, {"name", "Backdrop"}, {"z", 6}, {"shadows", "receive"}}).ok);
  REQUIRE(s.call("layer.set", json{{"index", 1}, {"name", "BackWall"}, {"z", 2}, {"thickness", 0.1}}).ok);
  REQUIRE(s.call("layer.set", json{{"index", 2}, {"name", "Walls"}, {"z", 1}, {"thickness", 1.0}}).ok);
  REQUIRE(s.call("layer.set", json{{"index", 3}, {"name", "Front"}, {"z", 0}, {"shadows", "cast"}}).ok);
  s.sprite("Sky", 0, {0, 3.5}, {16, 9});
  s.sprite("RoomBack", 1, {0, 2}, {6, 4});
  s.sprite("Ground", 2, {0, -0.5}, {16, 1});
  s.sprite("Ceiling", 2, {0, 4.2}, {6.8, 0.4});
  s.sprite("WallLeft", 2, {-3.2, 2}, {0.4, 4});
  s.sprite("WallRightLow", 2, {3.2, 0.75}, {0.4, 1.5});   // the window is the gap between these two
  s.sprite("WallRightHigh", 2, {3.2, 3.4}, {0.4, 1.2});
  s.sprite("Glass", 2, {3.2, 2.15}, {0.1, 1.3},
           json{{"Sprite", {{"size", {0.1, 1.3}}, {"tint", {0.6, 0.8, 1.0, 0.35}}}},
                {"LightMap2D", {{"transmit", {0.7, 0.86, 1.0}}}}});
  s.sprite("Tree", 2, {5.7, 1.2}, {0.25, 2.4});
  s.sprite("Post", 3, {-6, 1.3}, {0.8, 2.6});
  const Result lamp = s.call("scene.create_entity",
                             json{{"name", "Lamp"},
                                  {"components",
                                   {{"Transform2D", {{"pos", {0.6, 3.3}}, {"layer", 2}}},
                                    {"Light2D", {{"power", 7}, {"temperature_k", 3200}, {"radius", 0.0}}}}}});
  REQUIRE_MESSAGE(lamp.ok, lamp.error_text);
  const Result cam = s.call("scene.create_entity",
                            json{{"name", "Camera"},
                                 {"components",
                                  {{"Transform2D", {{"pos", {0, 3.5}}}}, {"Camera2D", {{"view_height", 9}}}}}});
  REQUIRE_MESSAGE(cam.ok, cam.error_text);
}

double arrives(const Result& probe, std::size_t light = 0) {
  return probe.value["lights"][light]["arrives"][0].get<double>();
}

}  // namespace

TEST_CASE("layer_set_list_delete_undo") {
  Session s;
  Result r = s.call("layer.set", json{{"index", 2}, {"name", "Walls"}, {"z", 1.0}, {"thickness", 1.0}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["created"] == true);
  CHECK(r.value["layer"]["shadows"] == "cast_receive");  // defaults for what was not given
  r = s.call("layer.set", json{{"index", 2}, {"shadows", "none"}, {"shadow_tint", {0.1, 0, 0}}, {"proxy", 5}});
  REQUIRE(r.ok);
  CHECK(r.value["created"] == false);
  CHECK(r.value["layer"]["name"] == "Walls");  // untouched fields stay
  CHECK(r.value["layer"]["proxy"] == 5);
  CHECK(s.scene.layers.defs.at(2).shadows == "none");

  CHECK(s.call("layer.set", json{{"index", 2}, {"shadows", "sometimes"}}).error_code == "InvalidParams");
  CHECK(s.call("layer.set", json{{"index", 2}, {"proxy", 2}}).error_code == "InvalidParams");
  CHECK(s.call("layer.set", json{{"index", 2}, {"thickness", -1}}).error_code == "InvalidParams");

  s.sprite("Thing", 7, {0, 0}, {1, 1});  // a layer that is only used, never defined
  r = s.call("layer.list");
  REQUIRE(r.ok);
  REQUIRE(r.value["layers"].size() == 2);
  CHECK(r.value["layers"][0]["index"] == 2);  // far to near: z 1, then layer 7 at its default z -7
  CHECK(r.value["layers"][1]["index"] == 7);
  CHECK(r.value["layers"][1]["defined"] == false);
  CHECK(r.value["layers"][1]["z"] == -7);
  CHECK(r.value["layers"][1]["entities"] == 1);

  REQUIRE(s.journal.undo().ok);  // the sprite
  REQUIRE(s.journal.undo().ok);  // second layer.set
  CHECK(s.scene.layers.defs.at(2).shadows == "cast_receive");
  CHECK_FALSE(s.scene.layers.defs.at(2).has_proxy);
  REQUIRE(s.journal.undo().ok);  // first layer.set: the definition is gone
  CHECK(s.scene.layers.defs.empty());
  REQUIRE(s.journal.redo().ok);
  CHECK(s.scene.layers.defs.at(2).name == "Walls");
  REQUIRE(s.call("layer.delete", json{{"index", 2}}).ok);
  CHECK(s.call("layer.delete", json{{"index", 2}}).error_code == "NotFound");
  REQUIRE(s.journal.undo().ok);
  CHECK(s.scene.layers.defs.count(2) == 1);
}

TEST_CASE("layers_json_roundtrip_and_plain_scenes_have_no_file") {
  TempDir t;
  Scene plain;
  plain.create("A");
  std::string err;
  REQUIRE_MESSAGE(save_scene_folder(plain, t.path / "plain", err), err);
  CHECK_FALSE(fs::exists(t.path / "plain" / "layers.json"));  // nothing changed for 2D scenes

  Session s;
  build_building(s);
  REQUIRE(s.call("scene.set_lighting", json{{"ambient", {0.1, 0.1, 0.2}}}).ok);
  REQUIRE(s.call("layer.set", json{{"index", 3}, {"casts_onto", {0, 1}}, {"proxy", 2}, {"shadow_opacity", 0.5}}).ok);
  REQUIRE_MESSAGE(save_scene_folder(s.scene, t.path / "b", err), err);
  REQUIRE(fs::exists(t.path / "b" / "layers.json"));
  Scene loaded;
  SceneIoError io;
  REQUIRE_MESSAGE(load_scene_folder(t.path / "b", loaded, io), io.text());
  CHECK(loaded.layers == s.scene.layers);
  CHECK(loaded.find(8)->light_map->transmit.x == doctest::Approx(0.7f));  // the glass pane's light map

  // Back to defaults: the file goes away. A broken file is a load error naming it.
  loaded.layers = SceneLayers{};
  REQUIRE(save_scene_folder(loaded, t.path / "b", err));
  CHECK_FALSE(fs::exists(t.path / "b" / "layers.json"));
  std::ofstream(t.path / "b" / "layers.json") << R"({"format":"kinex.layers","version":1,"layers":[{"index":1,"shadows":"maybe"}]})";
  CHECK_FALSE(load_scene_folder(t.path / "b", loaded, io));
  CHECK(io.file == "layers.json");
}

TEST_CASE("building_from_commands_lights_like_the_reference") {
  Session s;
  build_building(s);
  const json view{{"width", 320}, {"height", 180}};
  auto probe = [&](double x, double y, int layer) {
    json p = view;
    p["point"] = {x, y};
    p["layer"] = layer;
    const Result r = s.call("light2p.probe", p);
    REQUIRE_MESSAGE(r.ok, r.error_text);
    return r;
  };
  // The room's back wall is lit by the lamp.
  Result r = probe(0.6, 2.0, 1);
  CHECK(arrives(r) == doctest::Approx(1.0));
  CHECK(r.value["lights"][0]["name"] == "Lamp");
  CHECK(r.value["total"][0].get<double>() > 0.5);
  // The tree outside, on the line lamp -> window: lit through the glass, tinted by its light map.
  r = probe(5.7, 2.0, 2);
  CHECK(arrives(r) == doctest::Approx(0.7).epsilon(0.01));
  // Ground left of the building: the left wall has no window. The probe says who is in the way.
  r = probe(-6.0, -0.5, 2);
  CHECK(arrives(r) == 0.0);
  CHECK(r.value["lights"][0]["blocked_by"] == json::array({2}));
  // The backdrop behind the building: the room's back wall hides the lamp.
  r = probe(-1.0, 2.0, 0);
  CHECK(arrives(r) == 0.0);
  CHECK(r.value["lights"][0]["blocked_by"] == json::array({1}));

  // shadows: none on the back wall lets the lamp through to the backdrop.
  REQUIRE(s.call("layer.set", json{{"index", 1}, {"shadows", "none"}}).ok);
  CHECK(arrives(probe(-1.0, 2.0, 0)) == doctest::Approx(1.0));
  REQUIRE(s.journal.undo().ok);
  CHECK(arrives(probe(-1.0, 2.0, 0)) == 0.0);

  // A lamp of the "light layer": its own depth, between the foreground post and the walls.
  REQUIRE(s.call("scene.set", json{{"id", 11}, {"components", {{"Light2D", {{"depth", -0.5}}}}}}).ok);
  CHECK(s.scene.find(11)->light->depth == doctest::Approx(-0.5f));
  CHECK(s.call("light2p.probe", json{{"point", {0, 0}}, {"layer", 42}}).error_code == "NotFound");
}

TEST_CASE("light2p_render_writes_a_png_inside_the_project") {
  TempDir t;
  Session s;
  s.ctx.fs_root = t.path;
  build_building(s);
  Result r = s.call("light2p.render", json{{"path", "shots/building.png"}, {"width", 320}, {"height", 180}, {"quality", "fast"}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(fs::file_size(t.path / "shots" / "building.png") > 320u * 180u * 4u);
  CHECK(r.value["layers"].size() == 4);
  CHECK(r.value["lights"] == 1);
  CHECK(r.value["rays"].get<std::uint64_t>() > 0);
  CHECK(r.value["frame"][0] == -8);  // the camera: 9 m high, 16:9

  // The scene switch: no light is computed.
  REQUIRE(s.call("scene.set_lighting", json{{"enabled", false}}).ok);
  r = s.call("light2p.render", json{{"path", "off.png"}, {"width", 160}, {"height", 90}});
  REQUIRE(r.ok);
  CHECK(r.value["rays"] == 0);
  REQUIRE(s.journal.undo().ok);
  CHECK(s.scene.layers.lighting);

  CHECK(s.call("light2p.render", json{{"path", "../out.png"}}).error_code == "PathOutsideProject");
  CHECK(s.call("light2p.render", json{{"path", "a.txt"}}).error_code == "InvalidParams");
  CHECK(s.call("light2p.render", json{{"path", "big.png"}, {"width", 4096}, {"height", 4096}}).error_code == "InvalidParams");
  Session no_root;
  build_building(no_root);
  CHECK_FALSE(no_root.call("light2p.render", json{{"path", "x.png"}}).ok);  // no project folder: no file access
}

TEST_CASE("bridge_uses_images_light_maps_and_invisible_occluders") {
  Session s;
  // A 2x2 image: left column opaque, right column transparent.
  const ImageLoader loader = [](const std::string& name, int& w, int& h, std::vector<std::uint8_t>& px) {
    if (name != "half.png") return false;
    w = h = 2;
    px = {255, 0, 0, 255, 0, 0, 0, 0, 255, 0, 0, 255, 0, 0, 0, 0};
    return true;
  };
  s.sprite("Half", 0, {0, 0}, {2, 2}, json{{"Sprite", {{"size", {2, 2}}, {"image", "half.png"}}}});
  // No sprite: a collider with a light map is an invisible occluder.
  REQUIRE(s.call("scene.create_entity",
                 json{{"name", "Blocker"},
                      {"components",
                       {{"Transform2D", {{"pos", {3, 0}}, {"layer", 1}}},
                        {"Collider2D", {{"half", {0.5, 0.5}}}},
                        {"LightMap2D", json::object()}}}})
              .ok);
  StackView view;
  view.width = 80;
  view.height = 40;
  view.use_region = true;
  view.region_min = {-4, -2};
  view.region_max = {4, 2};
  light2p::LayerStack stack;
  StackMap map;
  std::string err;
  REQUIRE_MESSAGE(build_layer_stack(s.scene, view, &loader, stack, map, err), err);
  REQUIRE(stack.layers.size() == 2);
  auto texel = [&](int layer, float x, float y) {
    const int i = static_cast<int>((x + 4) / 8 * 80), j = static_cast<int>((2 - y) / 4 * 40);
    return static_cast<std::size_t>(j) * 80 + static_cast<std::size_t>(i);
  };
  const light2p::Layer& l0 = stack.layers[static_cast<std::size_t>(map.stack_of(0))];
  CHECK(l0.albedo[texel(0, -0.5f, 0) * 4 + 3] == 1.0f);   // opaque half: drawn and solid for light
  CHECK(l0.transmit[texel(0, -0.5f, 0) * 3] == 0.0f);
  CHECK(l0.albedo[texel(0, 0.5f, 0) * 4 + 3] == 0.0f);    // transparent half: nothing, light passes
  CHECK(l0.transmit[texel(0, 0.5f, 0) * 3] == 1.0f);
  const light2p::Layer& l1 = stack.layers[static_cast<std::size_t>(map.stack_of(1))];
  CHECK(l1.albedo[texel(1, 3, 0) * 4 + 3] == 0.0f);       // invisible...
  CHECK(l1.transmit[texel(1, 3, 0) * 3] == 0.0f);         // ...but blocks light

  // Without a loader the sprite is its plain rectangle.
  REQUIRE(build_layer_stack(s.scene, view, nullptr, stack, map, err));
  CHECK(stack.layers[static_cast<std::size_t>(map.stack_of(0))].albedo[texel(0, 0.5f, 0) * 4 + 3] == 1.0f);
  view.width = 0;
  CHECK_FALSE(build_layer_stack(s.scene, view, nullptr, stack, map, err));
}

TEST_CASE("undo_of_one_author_skips_others_and_reports_conflicts") {
  Session s;
  auto as = [&](Author who, const char* name, json params) {
    const Result r = s.reg.call(s.ctx, name, params, who);
    REQUIRE_MESSAGE(r.ok, r.error_text);
    return r;
  };
  const EntityId a = as(Author::Agent, "scene.create_entity", json{{"name", "A"}}).value["id"].get<EntityId>();
  const EntityId b = as(Author::Human, "scene.create_entity", json{{"name", "B"}}).value["id"].get<EntityId>();
  as(Author::Agent, "scene.set", json{{"id", a}, {"name", "A by agent"}});
  as(Author::Human, "scene.set", json{{"id", b}, {"name", "B by human"}});

  // "Roll back what the agent did": its newest command, although the human's is newer.
  Result r = s.reg.call(s.ctx, "journal.undo", json{{"of", "agent"}}, Author::Human);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(s.scene.find(a)->name == "A");
  CHECK(s.scene.find(b)->name == "B by human");  // untouched
  CHECK(s.journal.entries().back().author == Author::Human);  // who asked is recorded

  // The human then edits the agent's entity: undoing the agent's creation alone would wipe that edit.
  as(Author::Human, "scene.set", json{{"id", a}, {"name", "A fixed by human"}});
  r = s.reg.call(s.ctx, "journal.undo", json{{"of", "agent"}}, Author::Human);
  CHECK(r.error_code == "Conflict");
  CHECK(r.error_text.find("human") != std::string::npos);
  CHECK(s.scene.find(a) != nullptr);  // nothing was changed
  CHECK(s.scene.find(a)->name == "A fixed by human");
  CHECK(s.reg.call(s.ctx, "journal.undo", json{{"of", "file"}}, Author::Human).error_code == "NothingToUndo");
  CHECK(s.reg.call(s.ctx, "journal.undo", json{{"of", "script"}}, Author::Human).error_code == "InvalidParams");
}

TEST_CASE("undo_of_create_refuses_to_take_foreign_children") {
  Session s;
  const EntityId parent = s.call("scene.create_entity", json{{"name", "Parent"}}).value["id"].get<EntityId>();
  // A child that appears outside the journal (a file edit, a simulation).
  const EntityId child = s.scene.create("Child", parent);
  const Result r = s.journal.undo();
  CHECK(r.error_code == "Conflict");
  CHECK(s.scene.find(parent) != nullptr);
  CHECK(s.scene.find(child) != nullptr);
  s.scene.destroy(child);
  CHECK(s.journal.undo().ok);
  CHECK(s.scene.find(parent) == nullptr);
}

TEST_CASE("scene_files_are_replaced_atomically") {
  TempDir t;
  Session s;
  build_building(s);
  std::string err;
  REQUIRE_MESSAGE(save_scene_folder(s.scene, t.path / "sc", err), err);
  REQUIRE(s.call("scene.set", json{{"id", 2}, {"name", "Renamed"}}).ok);
  REQUIRE_MESSAGE(save_scene_folder(s.scene, t.path / "sc", err), err);
  int leftovers = 0;
  for (const auto& f : fs::recursive_directory_iterator(t.path))
    if (f.path().extension() == ".kinex-tmp") ++leftovers;
  CHECK(leftovers == 0);
  // A stale temp file that is a symlink is not followed.
  std::error_code ec;
  fs::create_symlink(t.path / "elsewhere.txt", t.path / "sc" / "scene.json.kinex-tmp", ec);
  if (!ec) {
    REQUIRE(s.call("scene.set", json{{"id", 2}, {"name", "Again"}}).ok);
    s.scene.name = "other";  // forces scene.json to be rewritten
    CHECK_FALSE(save_scene_folder(s.scene, t.path / "sc", err));
    CHECK_FALSE(fs::exists(t.path / "elsewhere.txt"));
  }
}
