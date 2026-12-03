// project.* commands: create/open/save a project folder.
#include <filesystem>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/log.h"
#include "core/paths.h"
#include "physics2d/physics2d.h"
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

Result project_info(const Context& ctx) {
  return Result::success(json{{"dir", u8(ctx.project->dir)},
                              {"name", ctx.project->name},
                              {"seed", ctx.project->seed},
                              {"main_scene", ctx.project->main_scene},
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
             {"template", json{{"enum", {"2d-empty"}}, {"description", "default 2d-empty"}}},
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

        Project proj;
        proj.dir = dir;
        proj.name = p.value("name", u8(dir.filename()));
        proj.seed = p.value("seed", std::uint64_t{1});
        Scene scene;
        std::string err;
        if (!apply_project_template(p.value("template", std::string("2d-empty")), scene, err))
          return Result::failure("InvalidParams", err);
        if (!save_project_file(proj, err) || !save_scene_folder(scene, dir / proj.main_scene, err))
          return Result::failure("IoError", err);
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
}

}  // namespace d3
