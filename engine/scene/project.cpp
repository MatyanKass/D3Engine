#include "scene/project.h"

#include <nlohmann/json.hpp>

#include "commands/schema.h"
#include "core/paths.h"
#include "scene/serialize_json.h"
#include "splash/splash.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const json& project_file_schema() {
  static const json s = json::parse(R"({
    "type": "object",
    "properties": {
      "format": {"enum": ["kinex.project"]},
      "version": {"type": "integer", "minimum": 1, "maximum": 1},
      "name": {"type": "string", "maxLength": 256},
      "seed": {"type": "integer", "minimum": 0},
      "main_scene": {"type": "string", "minLength": 1, "maxLength": 512},
      "physics_hz": {"type": "number", "minimum": 1, "maximum": 1000},
      "physics_backend": {"type": "string", "minLength": 1, "maxLength": 64},
      "splash": {"type": "object"}
    },
    "required": ["format", "version"],
    "additionalProperties": false
  })");
  return s;
}

}  // namespace

bool save_project_file(const Project& p, std::string& error) {
  json j{{"format", "kinex.project"},
         {"version", 1},
         {"name", p.name},
         {"seed", p.seed},
         {"main_scene", p.main_scene},
         {"physics_hz", p.physics_hz}};
  if (!p.physics_backend.empty()) j["physics_backend"] = p.physics_backend;
  if (p.splash.is_object()) j["splash"] = p.splash;
  return write_text_if_changed(p.dir / kProjectFileName, j.dump(2) + "\n", error);
}

bool load_project_file(const fs::path& dir, Project& out, std::string& error) {
  json j;
  std::string err;
  if (!read_json_file(dir / kProjectFileName, j, err) || !validate_schema(project_file_schema(), j, err, "project")) {
    error = std::string(kProjectFileName) + ": " + err;
    return false;
  }
  Project p;
  p.dir = dir;
  p.name = j.value("name", p.name);
  p.seed = j.value("seed", p.seed);
  p.main_scene = j.value("main_scene", p.main_scene);
  p.physics_hz = j.value("physics_hz", p.physics_hz);
  p.physics_backend = j.value("physics_backend", p.physics_backend);
  if (j.contains("splash")) {
    splash::Settings s;
    if (!splash::apply_json(j["splash"], s, err)) {
      error = std::string(kProjectFileName) + ": " + err;
      return false;
    }
    p.splash = j["splash"];
  }
  fs::path resolved;
  if (!resolve_inside(dir, p.main_scene, resolved, err)) {
    error = std::string(kProjectFileName) + ": main_scene: " + err;
    return false;
  }
  out = std::move(p);
  return true;
}

bool apply_project_template(const std::string& name, Scene& scene, std::string& error) {
  if (name != "2d-empty") {
    error = "template '" + name + "' needs the engine's templates folder (built in: 2d-empty)";
    return false;
  }
  scene.clear();
  scene.name = "main";
  const EntityId cam = scene.create("Camera");
  Entity* e = scene.find(cam);
  e->transform = Transform2D{};
  e->camera = Camera2D{};
  return true;
}

}  // namespace d3
