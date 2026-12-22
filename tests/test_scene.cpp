#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/paths.h"
#include "core/rng.h"
#include "scene/components.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_test_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void write_file(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out << text;
}

std::map<std::string, std::string> read_tree(const fs::path& root) {
  std::map<std::string, std::string> out;
  for (const auto& e : fs::recursive_directory_iterator(root))
    if (e.is_regular_file()) out[fs::relative(e.path(), root).generic_string()] = read_file(e.path());
  return out;
}

void write_scene_json(const fs::path& dir) {
  write_file(dir / "scene.json", R"({"format":"kinex.scene","version":1,"name":"main","next_id":10})");
}

void write_entity(const fs::path& dir, int id, int parent) {
  write_file(dir / "entities" / (std::to_string(id) + ".json"),
             json{{"id", id}, {"name", "E" + std::to_string(id)}, {"parent", parent}, {"components", json::object()}}
                 .dump());
}

Scene make_rich_scene() {
  Scene s;
  s.name = "main";
  const EntityId floor = s.create("Floor");
  const EntityId crate = s.create("Ящик", floor);
  const EntityId lamp = s.create("Lamp");
  const EntityId cam = s.create("Camera");
  Entity* f = s.find(floor);
  f->tags = {"ground", "static"};
  f->transform = Transform2D{{0.0f, -2.0f}, 0.0f, {1.0f, 1.0f}, 0};
  f->collider = Collider2D{};
  f->collider->half = {5.0f, 0.25f};
  f->body = RigidBody2D{};
  f->body->type = BodyType::Static;
  Entity* c = s.find(crate);
  c->transform = Transform2D{{0.1f, 0.5f}, 0.3f, {1.0f, 1.0f}, 2};
  c->sprite = Sprite{"sprites/crate.png", {1.0f, 0.9f, 0.8f, 1.0f}, {0.5f, 0.5f}};
  c->collider = Collider2D{};
  c->collider->shape = ColliderShape::Circle;
  c->collider->radius = 0.25f;
  c->body = RigidBody2D{};
  c->body->mass = 2.5f;
  c->script = Script{"scripts/crate.luau"};
  Entity* l = s.find(lamp);
  l->transform = Transform2D{};
  l->light = Light2D{};
  l->light->kind = Light2D::Spot;
  l->light->dir = {0.0f, -1.0f};
  l->light->spread = 0.7f;
  l->light->spectral = true;
  l->glass = Glass2D{};
  l->glass->polygon = {{-0.5f, 0.0f}, {0.5f, 0.0f}, {0.0f, 0.866f}};
  l->glass->abbe = 11.0f;
  l->mirror = Mirror2D{};
  l->mirror->curvature = 0.001f;
  Entity* k = s.find(cam);
  k->transform = Transform2D{};
  k->camera = Camera2D{};
  k->camera->zoom = 1.25f;
  return s;
}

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
  Result call(const char* name, const json& p, Author a = Author::Agent) { return reg.call(ctx, name, p, a); }
};

}  // namespace

TEST_CASE("roundtrip_json_identical") {
  TempDir t;
  const Scene a = make_rich_scene();
  std::string err;
  REQUIRE_MESSAGE(save_scene_folder(a, t.path / "A", err), err);

  Scene b;
  SceneIoError io;
  REQUIRE_MESSAGE(load_scene_folder(t.path / "A", b, io), io.text());
  CHECK(b.size() == a.size());
  CHECK(b.next_id() == a.next_id());
  for (const auto& [id, e] : a.entities()) {
    REQUIRE(b.find(id));
    CHECK(entity_to_json(*b.find(id)) == entity_to_json(e));
    CHECK(b.find(id)->children == e.children);
  }
  REQUIRE(save_scene_folder(b, t.path / "B", err));
  const auto ta = read_tree(t.path / "A");
  const auto tb = read_tree(t.path / "B");
  CHECK(ta == tb);
  CHECK(ta.size() == a.size() + 1);  // scene.json + one file per entity
  // Floats are written in shortest form, not as 0.10000000149011612.
  CHECK(ta.at("entities/2.json").find("0.1,") != std::string::npos);

  // Deleting an entity and saving again removes its stale file.
  Scene c = b;
  c.destroy(3);
  REQUIRE(save_scene_folder(c, t.path / "A", err));
  CHECK_FALSE(fs::exists(t.path / "A" / "entities" / "3.json"));
}

TEST_CASE("scene_load_parent_cycle_error") {
  TempDir t;
  Scene s = make_rich_scene();
  const std::size_t before = s.size();
  SceneIoError io;

  SUBCASE("cycle") {
    write_scene_json(t.path);
    write_entity(t.path, 1, 0);
    write_entity(t.path, 2, 3);
    write_entity(t.path, 3, 4);
    write_entity(t.path, 4, 2);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.message.find("cycle") != std::string::npos);
    CHECK((io.file.find("2.json") != std::string::npos || io.file.find("3.json") != std::string::npos ||
           io.file.find("4.json") != std::string::npos));
  }
  SUBCASE("self parent") {
    write_scene_json(t.path);
    write_entity(t.path, 5, 5);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("5.json") != std::string::npos);
    CHECK(io.message.find("cycle") != std::string::npos);
  }
  SUBCASE("missing parent") {
    write_scene_json(t.path);
    write_entity(t.path, 5, 99);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("5.json") != std::string::npos);
    CHECK(io.message.find("99") != std::string::npos);
  }
  SUBCASE("broken json") {
    write_scene_json(t.path);
    write_file(t.path / "entities" / "7.json", "{\"id\": 7, \"name\": ");
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("7.json") != std::string::npos);
  }
  SUBCASE("id does not match file name") {
    write_scene_json(t.path);
    write_entity(t.path, 8, 0);
    fs::rename(t.path / "entities" / "8.json", t.path / "entities" / "9.json");
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("9.json") != std::string::npos);
  }
  SUBCASE("wrong component field type") {
    write_scene_json(t.path);
    write_file(t.path / "entities" / "1.json",
               R"({"id":1,"name":"x","parent":0,"components":{"Transform2D":{"pos":"up"}}})");
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("1.json") != std::string::npos);
    CHECK(io.message.find("pos") != std::string::npos);
  }
  SUBCASE("unknown component") {
    write_scene_json(t.path);
    write_file(t.path / "entities" / "1.json", R"({"id":1,"name":"x","parent":0,"components":{"Teleporter":{}}})");
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.message.find("Teleporter") != std::string::npos);
  }
  SUBCASE("missing folder") {
    CHECK_FALSE(load_scene_folder(t.path / "nope", s, io));
    CHECK_FALSE(io.message.empty());
  }
  CHECK(s.size() == before);  // a failed load leaves the scene untouched
  CHECK_FALSE(io.text().empty());
}

TEST_CASE("describe_mentions_positions_in_meters") {
  Session ss;
  Result r = ss.call("scene.create_entity",
                     json::parse(R"({"name":"Floor","components":{
                       "Transform2D":{"pos":[0,-2]},
                       "Collider2D":{"shape":"box","half":[5,0.25]},
                       "RigidBody2D":{"type":"static"}}})"));
  REQUIRE_MESSAGE(r.ok, r.error_text);
  r = ss.call("scene.create_entity", json::parse(R"({"name":"Crate","components":{
                       "Transform2D":{"pos":[1.5,-1.25]},
                       "Collider2D":{"half":[0.5,0.5]},
                       "RigidBody2D":{"mass":3}}})"));
  REQUIRE_MESSAGE(r.ok, r.error_text);
  r = ss.call("scene.create_entity", json::parse(R"({"name":"Far","components":{"Transform2D":{"pos":[40,40]}}})"));
  REQUIRE(r.ok);

  r = ss.call("scene.describe", json::object());
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const std::string text = r.value.at("text").get<std::string>();
  MESSAGE(text);
  CHECK(text.find("meters") != std::string::npos);
  CHECK(text.find("Crate") != std::string::npos);
  CHECK(text.find("(1.50, -1.25) m") != std::string::npos);
  CHECK(text.find("(0.00, -2.00) m") != std::string::npos);
  CHECK(text.find("box 10.00 x 0.50 m") != std::string::npos);
  CHECK(text.find("3.00 kg") != std::string::npos);
  CHECK(text.find("Crate [2] touches Floor [1]") != std::string::npos);

  r = ss.call("scene.describe", json::parse(R"({"region":{"min":[30,30],"max":[50,50]}})"));
  REQUIRE(r.ok);
  const std::string region_text = r.value.at("text").get<std::string>();
  CHECK(region_text.find("Far") != std::string::npos);
  CHECK(region_text.find("Crate") == std::string::npos);

  r = ss.call("scene.describe", json{{"id", 2}});
  REQUIRE(r.ok);
  CHECK(r.value.at("text").get<std::string>().find("Crate") != std::string::npos);
  CHECK(ss.call("scene.describe", json{{"id", 77}}).error_code == "NotFound");
}

TEST_CASE("scene_commands_undo_redo_and_why") {
  Session ss;
  Result r = ss.call("scene.create_entity", json{{"name", "Parent"}}, Author::Human);
  REQUIRE(r.ok);
  const EntityId p = r.value.at("id").get<EntityId>();
  r = ss.call("scene.create_entity",
              json{{"name", "Child"}, {"parent", p}, {"components", {{"Transform2D", {{"pos", {1, 2}}}}}}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const EntityId c = r.value.at("id").get<EntityId>();
  CHECK(ss.scene.find(p)->children == std::vector<EntityId>{c});

  // set: rename + partial component merge, then undo restores.
  r = ss.call("scene.set", json{{"id", c}, {"name", "Renamed"}, {"components", {{"Transform2D", {{"rot", 1.5}}}}}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(ss.scene.find(c)->name == "Renamed");
  CHECK(ss.scene.find(c)->transform->pos.x == 1.0f);
  CHECK(ss.scene.find(c)->transform->rot == 1.5f);
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(c)->name == "Child");
  CHECK(ss.scene.find(c)->transform->rot == 0.0f);

  // Wrong types and cycles are rejected without changing anything.
  CHECK(ss.call("scene.set", json{{"id", c}, {"components", {{"Transform2D", {{"pos", "x"}}}}}}).error_code ==
        "InvalidParams");
  CHECK(ss.call("scene.set", json{{"id", p}, {"parent", c}}).error_code == "ParentCycle");
  CHECK(ss.call("scene.set", json{{"id", p}, {"parent", p}}).error_code == "ParentCycle");
  CHECK(ss.call("scene.set", json{{"id", c}, {"parent", 999}}).error_code == "ParentNotFound");
  CHECK(ss.call("scene.create_entity", json{{"name", "x"}, {"parent", 999}}).error_code == "ParentNotFound");
  CHECK(ss.scene.find(p)->parent == kNoEntity);

  // Remove a component with null.
  REQUIRE(ss.call("scene.set", json{{"id", c}, {"components", {{"Transform2D", nullptr}}}}).ok);
  CHECK_FALSE(ss.scene.find(c)->transform.has_value());
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(c)->transform.has_value());

  // Delete the subtree, undo brings both back with the same ids, redo deletes again.
  r = ss.call("scene.delete_entity", json{{"id", p}});
  REQUIRE(r.ok);
  CHECK(r.value.at("deleted").size() == 2);
  CHECK(ss.scene.size() == 0);
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.size() == 2);
  CHECK(ss.scene.find(c)->parent == p);
  REQUIRE(ss.journal.redo().ok);
  CHECK(ss.scene.size() == 0);
  REQUIRE(ss.journal.undo().ok);

  // Undo create, redo recreates with the same id.
  r = ss.call("scene.create_entity", json{{"name", "Temp"}});
  const EntityId tmp = r.value.at("id").get<EntityId>();
  REQUIRE(ss.journal.undo().ok);
  CHECK_FALSE(ss.scene.find(tmp));
  REQUIRE(ss.journal.redo().ok);
  CHECK(ss.scene.find(tmp));

  // why(child) shows human + agent history.
  const auto chain = ss.journal.why(c);
  CHECK(chain.size() >= 4);
  CHECK(chain.front().author == Author::Agent);

  // get / query
  r = ss.call("scene.get", json{{"id", c}});
  REQUIRE(r.ok);
  CHECK(r.value.at("entity").at("name") == "Child");
  CHECK(ss.call("scene.get", json{{"id", 4242}}).error_code == "NotFound");
  r = ss.call("scene.query", json{{"component", "Transform2D"}});
  REQUIRE(r.ok);
  CHECK(r.value.at("count") == 1);
  r = ss.call("scene.query", json{{"name", "par"}});
  CHECK(r.value.at("count") == 1);
  r = ss.call("scene.query", json{{"region", {{"min", {0.5, 1.5}}, {"max", {1.5, 2.5}}}}});
  CHECK(r.value.at("count") == 1);
  CHECK(ss.call("scene.query", json{{"component", "Nope"}}).error_code == "InvalidParams");
}

TEST_CASE("project_create_save_open_roundtrip") {
  TempDir t;
  Session ss;
  ss.ctx.fs_root = t.path;
  Result r = ss.call("project.create", json{{"path", "game"}, {"name", "Game"}, {"seed", 7}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(fs::exists(t.path / "game" / "kinex.project.json"));
  CHECK(ss.project.name == "Game");
  CHECK(ss.project.seed == 7u);
  CHECK(ss.scene.size() >= 1);  // template camera

  REQUIRE(ss.call("scene.create_entity", json{{"name", "Hero"}}).ok);
  REQUIRE(ss.call("project.save", json::object()).ok);
  CHECK(ss.call("project.create", json{{"path", "game"}}).error_code == "AlreadyExists");

  Session other;
  other.ctx.fs_root = t.path;
  r = other.call("project.open", json{{"path", "game"}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(other.scene.size() == ss.scene.size());
  CHECK(other.call("scene.query", json{{"name", "Hero"}}).value.at("count") == 1);
  CHECK(other.project.seed == 7u);
  CHECK_FALSE(other.journal.can_undo());

  // A broken entity file: open fails with the file name, the open scene stays.
  std::ofstream(t.path / "game" / "scenes" / "main" / "entities" / "1.json") << "{ broken";
  r = other.call("project.open", json{{"path", "game"}});
  CHECK_FALSE(r.ok);
  CHECK(r.error_text.find("1.json") != std::string::npos);
  CHECK(other.scene.size() == ss.scene.size());
}

TEST_CASE("project_create_copies_template_folder") {
  TempDir t;
  Session ss;
  ss.ctx.fs_root = t.path / "root";
  fs::create_directories(ss.ctx.fs_root);
  ss.ctx.templates_root = fs::path(KINEX_SOURCE_DIR) / "templates";
  const fs::path tpl = ss.ctx.templates_root / "2d-empty";

  Result r = ss.call("project.create", json{{"path", "game"}, {"name", "Game"}, {"template", "2d-empty"}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const fs::path game = ss.ctx.fs_root / "game";
  // Every file of the real template folder is there (scripts too), byte for byte except the project file.
  std::size_t files = 0;
  for (const auto& e : fs::recursive_directory_iterator(tpl)) {
    if (!e.is_regular_file()) continue;
    const fs::path rel = fs::relative(e.path(), tpl);
    CAPTURE(rel.generic_string());
    REQUIRE(fs::exists(game / rel));
    ++files;
    if (rel == "kinex.project.json") continue;
    std::ifstream a(e.path(), std::ios::binary), b(game / rel, std::ios::binary);
    std::stringstream sa, sb;
    sa << a.rdbuf();
    sb << b.rdbuf();
    CHECK(sa.str() == sb.str());
  }
  CHECK(files >= 10);
  CHECK(fs::exists(game / "scripts" / "box.luau"));
  // The opened scene is the template's scene; name/seed come from the call.
  std::size_t tpl_entities = 0;
  for (const auto& e : fs::directory_iterator(tpl / "scenes" / "main" / "entities")) tpl_entities += e.is_regular_file();
  CHECK(ss.scene.size() == tpl_entities);
  CHECK(ss.project.name == "Game");
  CHECK(ss.project.dir == fs::weakly_canonical(game));
  Project reread;
  std::string err;
  REQUIRE(load_project_file(game, reread, err));
  CHECK(reread.name == "Game");
  CHECK(reread.seed == 1u);

  // Still confined: the target must be inside the root, and an existing folder is not overwritten.
  CHECK(ss.call("project.create", json{{"path", "../out"}, {"template", "2d-empty"}}).error_code == "PathOutsideProject");
  CHECK_FALSE(fs::exists(t.path / "out"));
  CHECK(ss.call("project.create", json{{"path", "game"}, {"template", "2d-empty"}}).error_code == "AlreadyExists");

  // A symlink inside a template that points outside is not followed (skipped), nothing leaks.
  const fs::path fake_root = t.path / "tpls";
  fs::create_directories(fake_root);
  fs::copy(tpl, fake_root / "2d-empty", fs::copy_options::recursive);
  fs::create_directories(t.path / "secret");
  std::ofstream(t.path / "secret" / "key.txt") << "do not copy";
  std::error_code ec;
  const fs::path link = fake_root / "2d-empty" / "leak";
  fs::create_directory_symlink(t.path / "secret", link, ec);
#ifdef _WIN32
  if (ec) {  // no symlink privilege: a junction needs none and is the classic way out
    const std::string cmd = "cmd /c mklink /J \"" + link.string() + "\" \"" + (t.path / "secret").string() + "\" >NUL";
    ec = std::system(cmd.c_str()) == 0 && fs::exists(link / "key.txt") ? std::error_code() : std::make_error_code(std::errc::not_supported);
  }
#endif
  if (!ec) {
    ss.ctx.templates_root = fake_root;
    r = ss.call("project.create", json{{"path", "game2"}, {"template", "2d-empty"}});
    REQUIRE_MESSAGE(r.ok, r.error_text);
    CHECK_FALSE(fs::exists(ss.ctx.fs_root / "game2" / "leak" / "key.txt"));
    CHECK(fs::exists(ss.ctx.fs_root / "game2" / "scripts" / "box.luau"));
  } else {
    MESSAGE("symlink part skipped (no symlink privilege): " << ec.message());
  }
}

TEST_CASE("project_paths_stay_inside_root") {
  TempDir t;
  Session ss;
  ss.ctx.fs_root = t.path / "root";
  fs::create_directories(ss.ctx.fs_root);
  for (const char* bad : {"../escape", "..\\..\\Windows", "a/../../b", "C:\\Windows", "/etc"}) {
    CAPTURE(bad);
    const Result r = ss.call("project.create", json{{"path", bad}});
    CHECK_FALSE(r.ok);
    CHECK(r.error_code == "PathOutsideProject");
    CHECK(ss.call("project.open", json{{"path", bad}}).error_code == "PathOutsideProject");
  }
  CHECK_FALSE(fs::exists(t.path / "escape"));
  fs::path out;
  std::string err;
  CHECK(resolve_inside(ss.ctx.fs_root, "sub/dir", out, err));
  CHECK(resolve_inside(ss.ctx.fs_root, "a/../b", out, err));
  CHECK_FALSE(resolve_inside(ss.ctx.fs_root, std::string("a\0b", 3), out, err));
}

TEST_CASE("components_schema_lists_units") {
  const json schema = components_schema();
  CHECK(schema.at("properties").contains("Transform2D"));
  CHECK(schema.at("properties").contains("Light2D"));
  CHECK(schema.at("properties").contains("Glass2D"));
  CHECK(schema.at("properties").contains("Mirror2D"));
  const json& pos = schema.at("properties").at("Transform2D").at("properties").at("pos");
  CHECK(pos.at("x-units") == "m");
  const json& rot = schema.at("properties").at("Transform2D").at("properties").at("rot");
  CHECK(rot.at("x-units") == "rad");
}

TEST_CASE("scene_load_rejects_ambiguous_entity_file_names") {
  TempDir t;
  Scene s;
  SceneIoError io;
  write_scene_json(t.path);
  write_entity(t.path, 1, 0);
  const std::string seven = json{{"id", 7}, {"name", "Seven"}, {"parent", 0}}.dump();

  SUBCASE("duplicate id names both files") {
    write_entity(t.path, 7, 0);
    write_file(t.path / "entities" / "007.json", seven);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.message.find("duplicate entity id 7") != std::string::npos);
    CHECK(io.text().find("007.json") != std::string::npos);
    CHECK(io.text().find("entities/7.json") != std::string::npos);
  }
  SUBCASE("leading zeros alone") {
    write_file(t.path / "entities" / "007.json", seven);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("007.json") != std::string::npos);
    CHECK(io.message.find("7.json") != std::string::npos);
  }
  SUBCASE("zero id") {
    write_file(t.path / "entities" / "0.json", seven);
    CHECK_FALSE(load_scene_folder(t.path, s, io));
    CHECK(io.file.find("0.json") != std::string::npos);
  }
  SUBCASE("non-numeric names are still not entity files") {
    write_file(t.path / "entities" / "+7.json", seven);
    write_file(t.path / "entities" / "notes.json", "{}");
    write_file(t.path / "entities" / "7.json.bak", seven);
    REQUIRE_MESSAGE(load_scene_folder(t.path, s, io), io.text());
    CHECK(s.size() == 1);
  }
  CHECK(s.size() <= 1);

  // Saving cleans a stale zero-padded twin so the folder loads again.
  Scene two;
  two.create("A");
  std::string err;
  TempDir t2;
  REQUIRE(save_scene_folder(two, t2.path, err));
  write_file(t2.path / "entities" / "01.json", R"({"id":1,"name":"Old"})");
  CHECK_FALSE(load_scene_folder(t2.path, s, io));
  REQUIRE(save_scene_folder(two, t2.path, err));
  REQUIRE_MESSAGE(load_scene_folder(t2.path, s, io), io.text());
  CHECK(s.find(1)->name == "A");
}

TEST_CASE("scene_set_undo_restores_only_what_the_call_changed") {
  Session ss;
  Result r = ss.call("scene.create_entity",
                     json{{"name", "Ball"},
                          {"components", {{"Transform2D", {{"pos", {1, 2}}}}, {"Sprite", {{"image", "a.png"}}}}}});
  REQUIRE(r.ok);
  const EntityId id = r.value.at("id").get<EntityId>();

  // Rename, then the simulation moves the body (write_back bypasses the journal).
  REQUIRE(ss.call("scene.set", json{{"id", id}, {"name", "Renamed"}}).ok);
  ss.scene.find(id)->transform->pos = {5.0f, -3.0f};
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(id)->name == "Ball");
  CHECK(ss.scene.find(id)->transform->pos.x == 5.0f);  // not teleported back
  CHECK(ss.scene.find(id)->transform->pos.y == -3.0f);
  REQUIRE(ss.journal.redo().ok);
  CHECK(ss.scene.find(id)->name == "Renamed");
  CHECK(ss.scene.find(id)->transform->pos.x == 5.0f);

  // Per field: undoing a rotation edit keeps the position the simulation reached.
  REQUIRE(ss.call("scene.set", json{{"id", id}, {"components", {{"Transform2D", {{"rot", 1.5}}}}}}).ok);
  ss.scene.find(id)->transform->pos = {9.0f, 9.0f};
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(id)->transform->rot == 0.0f);
  CHECK(ss.scene.find(id)->transform->pos.x == 9.0f);
  REQUIRE(ss.journal.redo().ok);
  CHECK(ss.scene.find(id)->transform->rot == 1.5f);
  CHECK(ss.scene.find(id)->transform->pos.x == 9.0f);
  REQUIRE(ss.journal.undo().ok);

  // Added component: undo removes it, other components untouched; redo adds it again.
  REQUIRE(ss.call("scene.set", json{{"id", id}, {"tags", {"hot"}}, {"components", {{"Collider2D", {{"radius", 2.0}}}}}}).ok);
  ss.scene.find(id)->sprite->image = "b.png";
  REQUIRE(ss.journal.undo().ok);
  CHECK_FALSE(ss.scene.find(id)->collider.has_value());
  CHECK(ss.scene.find(id)->tags.empty());
  CHECK(ss.scene.find(id)->sprite->image == "b.png");
  REQUIRE(ss.journal.redo().ok);
  CHECK(ss.scene.find(id)->collider->radius == 2.0f);
  CHECK(ss.scene.find(id)->has_tag("hot"));

  // Removed component comes back whole.
  REQUIRE(ss.call("scene.set", json{{"id", id}, {"components", {{"Sprite", nullptr}}}}).ok);
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(id)->sprite->image == "b.png");

  // Parent change.
  const EntityId p = ss.call("scene.create_entity", json{{"name", "P"}}).value.at("id").get<EntityId>();
  REQUIRE(ss.call("scene.set", json{{"id", id}, {"parent", p}}).ok);
  REQUIRE(ss.journal.undo().ok);
  CHECK(ss.scene.find(id)->parent == kNoEntity);
  CHECK(ss.scene.find(p)->children.empty());
}
