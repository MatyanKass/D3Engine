// project.* commands: create/open/save a project folder.
#include <filesystem>
#include <set>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/log.h"
#include "core/paths.h"
#include "physics2d/backends.h"
#include "physics2d/physics2d.h"
#include "physics3d/backends.h"
#include "physics3d/physics3d.h"
#include "scene/components.h"
#include "scene/layers.h"
#include "scene/project.h"
#include "scene/serialize_json.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json path_schema(const char* doc) {
  return json{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}, {"description", doc}};
}

std::string u8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}

Result need_session(Context& ctx) {
  if (!ctx.scene || !ctx.project) return Result::failure("NoProject", "this session has no scene/project slot");
  return Result::success();
}

bool resolve(Context& ctx, const std::string& user, fs::path& out, Result& fail) {
  std::string err;
  if (!resolve_inside(ctx.fs_root, user, out, err)) {
    fail = Result::failure("PathOutsideProject", err);
    return false;
  }
  return true;
}

// Swap in a freshly loaded project; undo history of the old scene is dropped.
void adopt(Context& ctx, Project p, Scene s) {
  *ctx.project = std::move(p);
  *ctx.scene = std::move(s);
  ++ctx.scene_epoch;
  if (ctx.journal) ctx.journal->clear_history();
  if (ctx.physics) {
    std::string err;
    if (!ctx.physics->build(*ctx.scene, err)) Log::error("physics: rebuild after project load failed: {}", err);
  }
}

// Copies the template folder `src` into the (empty, confined) project folder `dst`.
// Only plain folders and regular files; symlinks/junctions and anything else are
// skipped, every target is checked with resolve_inside, and the size is capped.
bool copy_template_folder(const fs::path& src, const fs::path& dst, std::string& error) {
  constexpr std::size_t kMaxFiles = 10000;
  constexpr std::uintmax_t kMaxBytes = 512ull << 20;
  std::size_t files = 0;
  std::uintmax_t bytes = 0;
  std::error_code ec;
  fs::recursive_directory_iterator it(src, fs::directory_options::none, ec), end;
  if (ec) {
    error = "cannot read template folder: " + ec.message();
    return false;
  }
  for (; it != end; it.increment(ec)) {
    if (ec) {
      error = "cannot read template folder: " + ec.message();
      return false;
    }
    const fs::directory_entry& e = *it;
    const fs::path rel = e.path().lexically_relative(src);
    // The entry itself, not what it points to: symlinks and junctions are never followed.
    const fs::file_type type = e.symlink_status(ec).type();
    if (ec || (type != fs::file_type::directory && type != fs::file_type::regular)) {
      it.disable_recursion_pending();
      Log::warn("project.create: template entry '{}' is not a plain file or folder; skipped", u8(rel));
      ec.clear();
      continue;
    }
    fs::path target;
    if (rel.empty() || !resolve_inside(dst, u8(rel), target, error)) {
      error = "template entry escapes the project folder: " + error;
      return false;
    }
    if (type == fs::file_type::directory) {
      fs::create_directories(target, ec);
    } else {
      bytes += e.file_size(ec);
      if (++files > kMaxFiles || bytes > kMaxBytes) {
        error = "template is too large";
        return false;
      }
      fs::copy_file(e.path(), target, fs::copy_options::none, ec);
    }
    if (ec) {
      error = "cannot copy '" + u8(rel) + "': " + ec.message();
      return false;
    }
  }
  return true;
}

Result project_info(const Context& ctx) {
  return Result::success(json{{"dir", u8(ctx.project->dir)},
                              {"name", ctx.project->name},
                              {"seed", ctx.project->seed},
                              {"main_scene", ctx.project->main_scene},
                              {"physics_backend", ctx.project->physics_backend.empty()
                                                      ? default_physics_backend()
                                                      : ctx.project->physics_backend},
                              {"entities", ctx.scene->size()}});
}

}  // namespace

void register_project_commands(Registry& reg) {
  reg.add(CommandDesc{
      "project.create", "project", "Create a new project folder from a template and open it.",
      json{{"type", "object"},
           {"properties",
            {{"path", path_schema("new project folder (inside the allowed root)")},
             {"name", json{{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
             {"template", json{{"enum", {"2d-empty", "2dplus-building", "3d-playground", "sandbox"}},
                              {"description", "default 2d-empty; 2dplus-building = the 2D+ light reference scene; "
                                              "3d-playground = 3D bodies, a car, a character, water, a door (D3 Physics, no 3D renderer); "
                                              "sandbox = a cell world (sand, water, fire; D3 Physics)"}}},
             {"seed", json{{"type", "integer"}, {"minimum", 0}, {"description", "deterministic RNG seed; default 1"}}}}},
           {"required", {"path"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"dir":{"type":"string"},"name":{"type":"string"}}})"),
      {"fs.write", "scene.write"}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_session(ctx); !r.ok) return r;
        fs::path dir;
        Result fail;
        if (!resolve(ctx, p["path"].get<std::string>(), dir, fail)) return fail;
        std::error_code ec;
        if (fs::exists(dir, ec) && !(fs::is_directory(dir, ec) && fs::is_empty(dir, ec)))
          return Result::failure("AlreadyExists", "'" + p["path"].get<std::string>() + "' exists and is not empty");
        fs::create_directories(dir, ec);
        if (ec) return Result::failure("IoError", "cannot create folder: " + ec.message());

        const std::string tpl = p.value("template", std::string("2d-empty"));
        Project proj;
        Scene scene;
        std::string err;
        const fs::path tpl_dir = ctx.templates_root.empty() ? fs::path() : ctx.templates_root / tpl;
        if (!tpl_dir.empty() && fs::is_regular_file(tpl_dir / kProjectFileName, ec)) {
          // The real template folder: scenes, scripts, images; then our name/seed.
          if (!copy_template_folder(tpl_dir, dir, err)) return Result::failure("IoError", err);
          if (!load_project_file(dir, proj, err)) return Result::failure("ProjectLoadError", err);
          proj.name = p.value("name", u8(dir.filename()));
          if (p.contains("seed")) proj.seed = p["seed"].get<std::uint64_t>();
          if (!save_project_file(proj, err)) return Result::failure("IoError", err);
          SceneIoError io;
          if (!load_scene_folder(dir / proj.main_scene, scene, io))
            return Result::failure("SceneLoadError", proj.main_scene + "/" + io.text());
        } else {
          proj.dir = dir;
          proj.name = p.value("name", u8(dir.filename()));
          proj.seed = p.value("seed", std::uint64_t{1});
          if (!apply_project_template(tpl, scene, err)) return Result::failure("InvalidParams", err);
          if (!save_project_file(proj, err) || !save_scene_folder(scene, dir / proj.main_scene, err))
            return Result::failure("IoError", err);
        }
        adopt(ctx, std::move(proj), std::move(scene));
        return project_info(ctx);
      },
      nullptr});

  reg.add(CommandDesc{
      "project.open", "project",
      "Open a project folder: loads kinex.project.json and its main scene. Fails with the offending file name.",
      json{{"type", "object"},
           {"properties", {{"path", path_schema("project folder")}}},
           {"required", {"path"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"dir":{"type":"string"},"entities":{"type":"integer"}}})"),
      {"fs.read", "scene.write"}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_session(ctx); !r.ok) return r;
        fs::path dir;
        Result fail;
        if (!resolve(ctx, p["path"].get<std::string>(), dir, fail)) return fail;
        Project proj;
        std::string err;
        if (!load_project_file(dir, proj, err)) return Result::failure("ProjectLoadError", err);
        Scene scene;
        SceneIoError io;
        if (!load_scene_folder(dir / proj.main_scene, scene, io))
          return Result::failure("SceneLoadError", proj.main_scene + "/" + io.text());
        adopt(ctx, std::move(proj), std::move(scene));
        return project_info(ctx);
      },
      nullptr});

  reg.add(CommandDesc{
      "project.save", "project", "Save the open project and its main scene to disk.",
      json{{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"dir":{"type":"string"},"entities":{"type":"integer"}}})"),
      {"fs.write"}, false,
      [](Context& ctx, const json&) {
        if (Result r = need_session(ctx); !r.ok) return r;
        if (ctx.project->dir.empty()) return Result::failure("NoProject", "no project is open");
        std::string err;
        fs::path scene_dir;
        if (!resolve_inside(ctx.project->dir, ctx.project->main_scene, scene_dir, err))
          return Result::failure("PathOutsideProject", err);
        if (!save_project_file(*ctx.project, err) || !save_scene_folder(*ctx.scene, scene_dir, err))
          return Result::failure("IoError", err);
        return project_info(ctx);
      },
      nullptr});

  reg.add(CommandDesc{
      "project.sync_files", "project",
      "Bring the open scene in line with its files on disk after someone edited them directly (an editor, git, "
      "an agent writing JSON). Every difference becomes an ordinary command by author `file` (create, set, "
      "delete, layer settings), so `why` and undo cover it. A scene folder that does not load changes nothing.",
      json::parse(R"J({"type":"object","properties":{
        "ids":{"type":"array","items":{"type":"integer","minimum":1},"maxItems":100000,
               "description":"only these entities (unsaved edits of the others are kept); absent = the whole scene"},
        "layers":{"type":"boolean","description":"also take layers.json; default: true without ids, false with ids"}},
        "additionalProperties":false})J"),
      json::parse(R"({"type":"object","properties":{"created":{"type":"integer"},"changed":{"type":"integer"},)"
                  R"("deleted":{"type":"integer"},"layers_changed":{"type":"boolean"}}})"),
      {"fs.read", "scene.write"}, false,
      [](Context& ctx, const json& p) {
        if (Result r = need_session(ctx); !r.ok) return r;
        if (ctx.project->dir.empty() || !ctx.registry) return Result::failure("NoProject", "no project is open");
        const bool all = !p.contains("ids");
        std::set<EntityId> only;
        if (!all)
          for (const json& v : p["ids"]) only.insert(v.get<EntityId>());
        const auto want = [&](EntityId id) { return all || only.count(id) > 0; };
        const bool take_layers = p.value("layers", all);
        Scene disk;
        SceneIoError io;
        if (!load_scene_folder(ctx.project->dir / ctx.project->main_scene, disk, io))
          return Result::failure("SceneLoadError", ctx.project->main_scene + "/" + io.text());
        Registry& reg = *ctx.registry;
        Scene& scene = *ctx.scene;
        const std::string session = ctx.session;
        int created = 0, changed = 0, deleted = 0;
        std::string first_error;
        const auto run = [&](const char* name, json params) {
          const Result r = reg.call(ctx, name, params, Author::File);
          if (!r.ok && first_error.empty()) first_error = std::string(name) + ": " + r.error_text;
          return r.ok;
        };
        // Deleted on disk (a parent takes its children with it).
        std::vector<EntityId> gone;
        for (const auto& [id, e] : scene.entities())
          if (want(id) && !disk.find(id)) gone.push_back(id);
        for (EntityId id : gone)
          if (scene.find(id) && run("scene.delete_entity", json{{"id", id}})) ++deleted;
        // New on disk, parents first.
        std::vector<EntityId> fresh;
        for (const auto& [id, e] : disk.entities())
          if (want(id) && !scene.find(id)) fresh.push_back(id);
        for (bool progress = true; progress && !fresh.empty();) {
          progress = false;
          for (auto it = fresh.begin(); it != fresh.end();) {
            const Entity& e = *disk.find(*it);
            if (e.parent != kNoEntity && !scene.find(e.parent)) {
              ++it;
              continue;
            }
            json p{{"id", e.id}, {"name", e.name}, {"parent", e.parent}, {"tags", e.tags},
                   {"components", components_to_json(e)}};
            if (run("scene.create_entity", std::move(p))) ++created;
            it = fresh.erase(it);
            progress = true;
          }
        }
        // Changed on disk: the file's fields, and null for components the file no longer has.
        for (const auto& [id, e] : disk.entities()) {
          const Entity* cur = scene.find(id);
          if (!want(id) || !cur || entity_to_json(*cur) == entity_to_json(e)) continue;
          json comps = components_to_json(e);
          // Named local: items() of a temporary dangles inside a range-for (empty keys on MSVC).
          const json current = components_to_json(*cur);
          for (const auto& [name, value] : current.items())
            if (!comps.contains(name)) comps[name] = nullptr;
          if (run("scene.set", json{{"id", id}, {"name", e.name}, {"parent", e.parent}, {"tags", e.tags},
                                    {"components", std::move(comps)}}))
            ++changed;
        }
        const bool layers_changed = take_layers && !(scene.layers == disk.layers);
        if (layers_changed) {
          std::vector<int> drop;
          for (const auto& [index, d] : scene.layers.defs)
            if (!disk.layers.defs.count(index)) drop.push_back(index);
          for (int index : drop) run("layer.delete", json{{"index", index}});
          for (const auto& [index, d] : disk.layers.defs)
            if (!scene.layers.defs.count(index) || !(scene.layers.defs.at(index) == d)) run("layer.set", layer_to_json(index, d));
          if (scene.layers.lighting != disk.layers.lighting || !(scene.layers.ambient == disk.layers.ambient))
            run("scene.set_lighting",
                json{{"enabled", disk.layers.lighting},
                     {"ambient", json::array({disk.layers.ambient.x, disk.layers.ambient.y, disk.layers.ambient.z})}});
        }
        scene.set_next_id(disk.next_id());
        ctx.session = session;
        if (!first_error.empty()) return Result::failure("SyncFailed", "some file changes could not be applied: " + first_error);
        return Result::success(json{{"created", created}, {"changed", changed}, {"deleted", deleted},
                                    {"layers_changed", layers_changed}});
      },
      nullptr});

  // Switching backends restarts the running simulation (scene_epoch): live velocities
  // and contacts are lost, the scene itself is kept. Saved to the file by project.save.
  const auto set_backend = [](Context& ctx, const std::string& name) {
    ctx.project->physics_backend = name;
    ++ctx.scene_epoch;
  };
  reg.add(CommandDesc{
      "project.set_physics_backend", "project",
      "Choose the 2D physics backend of the open project (see physics.info for the list). The running "
      "simulation restarts with the new backend; the scene is kept, live velocities are not. Saved by "
      "project.save.",
      json{{"type", "object"},
           {"properties",
            {{"backend", json{{"type", "string"},
                              {"minLength", 1},
                              {"maxLength", 64},
                              {"description", "backend name, e.g. box2d or d3physics"}}}}},
           {"required", {"backend"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"backend":{"type":"string"},"previous":{"type":"string"}}})"),
      {"project.write"}, true,
      [set_backend](Context& ctx, const json& p) {
        if (Result r = need_session(ctx); !r.ok) return r;
        if (ctx.project->dir.empty()) return Result::failure("NoProject", "no project is open");
        const std::string want = p["backend"].get<std::string>();
        bool known = false;
        std::string names;
        for (const PhysicsBackendInfo& b : physics_backends()) {
          known = known || b.name == want;
          names += (names.empty() ? "" : ", ") + b.name;
        }
        if (!known)
          return Result::failure("NotFound", "no physics backend '" + want + "' in this build (available: " +
                                                 (names.empty() ? "none" : names) + ")");
        const std::string previous = ctx.project->physics_backend;
        set_backend(ctx, want);
        ctx.undo_data = json{{"previous", previous}};
        return Result::success(json{{"backend", want},
                                    {"previous", previous.empty() ? default_physics_backend() : previous}});
      },
      [set_backend](Context& ctx, const json& u) {
        if (Result r = need_session(ctx); !r.ok) return r;
        set_backend(ctx, u.value("previous", std::string()));
        return Result::success();
      }});

  const auto set_backend3 = [](Context& ctx, const std::string& name) {
    ctx.project->physics3d_backend = name;
    ++ctx.scene_epoch;
  };
  reg.add(CommandDesc{
      "project.set_physics3d_backend", "project",
      "Choose the 3D physics backend of the open project (see physics3d.info for the list). The running "
      "simulation restarts, live velocities are lost. Saved by project.save.",
      json{{"type", "object"},
           {"properties",
            {{"backend", json{{"type", "string"}, {"minLength", 1}, {"maxLength", 64}, {"description", "backend name, e.g. d3physics"}}}}},
           {"required", {"backend"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"backend":{"type":"string"},"previous":{"type":"string"}}})"),
      {"project.write"}, true,
      [set_backend3](Context& ctx, const json& p) {
        if (Result r = need_session(ctx); !r.ok) return r;
        if (ctx.project->dir.empty()) return Result::failure("NoProject", "no project is open");
        const std::string want = p["backend"].get<std::string>();
        bool known = false;
        std::string names;
        for (const Physics3DBackendInfo& b : physics3d_backends()) {
          known = known || b.name == want;
          names += (names.empty() ? "" : ", ") + b.name;
        }
        if (!known)
          return Result::failure("NotFound", "no 3D physics backend '" + want + "' in this build (available: " +
                                                 (names.empty() ? "none" : names) + ")");
        const std::string previous = ctx.project->physics3d_backend;
        set_backend3(ctx, want);
        ctx.undo_data = json{{"previous", previous}};
        return Result::success(json{{"backend", want}, {"previous", previous.empty() ? std::string(kDefaultPhysics3DBackend) : previous}});
      },
      [set_backend3](Context& ctx, const json& u) {
        if (Result r = need_session(ctx); !r.ok) return r;
        set_backend3(ctx, u.value("previous", std::string()));
        return Result::success();
      }});
}

}  // namespace d3
