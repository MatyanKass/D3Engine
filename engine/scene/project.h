// Kinex (D3 Engine) — project: a folder with kinex.project.json and scenes.
//
//   <dir>/kinex.project.json  {"format":"kinex.project","version":1,"name":..,
//                              "seed":..,"main_scene":"scenes/main","physics_hz":60,
//                              "physics_backend":"box2d",  (optional; absent = engine default)
//                              "audio_backend":"mixer",   (optional; absent = engine default)
//                              "audio_head":"sfx/head.bin", (optional; docs/audio.md)
//                              "splash":{...},             (optional; engine/splash/splash.h)
//                              "cells":{"threads":0,"optimization":"light"}}  (optional; cell world speed)
//   <dir>/scenes/main/        scene folder (see serialize_json.h)
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

#include "scene/scene.h"

namespace d3 {

struct Project {
  std::filesystem::path dir;  // absolute; empty = no project open
  std::string name = "Untitled";
  std::uint64_t seed = 1;                    // deterministic RNG seed
  std::string main_scene = "scenes/main";    // project-relative scene folder
  double physics_hz = 60.0;                  // fixed simulation step rate
  // 2D physics backend by name (physics2d/backends.h); empty = the engine default.
  // Written to the file only when set, so existing projects keep following the default.
  std::string physics_backend;
  std::string audio_backend;  // the same for sound (audio/backends.h)
  std::string audio_head;     // measured head (HRTF bank) inside the project; empty = the computed one
  // "Made with Kinex" splash settings (engine/splash/splash.h); null = engine defaults.
  // Validated on load; written to the file only when set.
  nlohmann::json splash;
  // Cell world (CellWorld2D) speed: threads for gas pressure and heat (0 = all cores; the
  // result is the same for any value) and the optimization mode 0 off, 1 light (default,
  // exact), 2 medium, 3 strong, 4 ultra (2..4 change behaviour a little). Written to the
  // file only when not the defaults.
  int cells_threads = 0;
  int cells_optimization = 1;
};

inline constexpr const char* kProjectFileName = "kinex.project.json";

bool save_project_file(const Project& p, std::string& error);
// Reads <dir>/kinex.project.json into out (out.dir = dir). Validates fields;
// main_scene must stay inside the project folder.
bool load_project_file(const std::filesystem::path& dir, Project& out, std::string& error);

// Fills `scene` from a template. Known: "2d-empty" (a Camera entity).
bool apply_project_template(const std::string& name, Scene& scene, std::string& error);

}  // namespace d3
