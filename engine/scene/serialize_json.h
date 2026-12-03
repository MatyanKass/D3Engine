// Kinex (D3 Engine) — scene <-> folder of JSON files. The on-disk format is
// still experimental (spec): keep all knowledge of it in this module.
//
//   <dir>/scene.json            {"format":"kinex.scene","version":1,"name":..,"next_id":N}
//   <dir>/entities/<id>.json    {"id":..,"name":..,"parent":0|id,"tags":[..],"components":{..}}
//
// One file per entity, stable ids, sorted keys, LF, shortest float form, so
// git diffs stay readable. Files are untrusted input: loading validates every
// file and reports the offending file instead of crashing.
#pragma once

#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

#include "scene/entity.h"
#include "scene/scene.h"

namespace d3 {

struct SceneIoError {
  std::string file;     // offending file (may be empty)
  std::string message;
  std::string text() const;  // "<file>: <message>"
};

// Entity snapshot (no children: they are derived from parent links).
nlohmann::json entity_to_json(const Entity& e);
bool entity_from_json(const nlohmann::json& j, Entity& out, std::string& error);

bool save_scene_folder(const Scene& scene, const std::filesystem::path& dir, std::string& error);
// On failure `out` is left unchanged.
bool load_scene_folder(const std::filesystem::path& dir, Scene& out, SceneIoError& error);

// Helpers shared with project files.
// Files over max_bytes (and over 16 MB in any case) are refused unread; JSON
// nesting is capped at 64 levels.
bool read_json_file(const std::filesystem::path& file, nlohmann::json& out, std::string& error,
                    std::uintmax_t max_bytes = std::uintmax_t(16) << 20);
bool write_text_if_changed(const std::filesystem::path& file, const std::string& text, std::string& error);

}  // namespace d3
