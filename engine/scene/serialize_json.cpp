#include "scene/serialize_json.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>

#include "commands/schema.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::uintmax_t kMaxFileBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxEntities = 1000000;
constexpr const char* kSceneFormat = "kinex.scene";
constexpr int kSceneVersion = 1;
constexpr int kMaxJsonDepth = 64;

const json& entity_file_schema() {
  static const json s = json::parse(R"({
    "type": "object",
    "properties": {
      "id": {"type": "integer", "minimum": 1},
      "name": {"type": "string", "maxLength": 256},
      "parent": {"type": "integer", "minimum": 0},
      "tags": {"type": "array", "items": {"type": "string", "maxLength": 128}, "maxItems": 64},
      "components": {"type": "object"}
    },
    "required": ["id", "name"],
    "additionalProperties": false
  })");
  return s;
}

const json& scene_file_schema() {
  static const json s = json::parse(R"({
    "type": "object",
    "properties": {
      "format": {"enum": ["kinex.scene"]},
      "version": {"type": "integer", "minimum": 1, "maximum": 1},
      "name": {"type": "string", "maxLength": 256},
      "next_id": {"type": "integer", "minimum": 1}
    },
    "required": ["format", "version"],
    "additionalProperties": false
  })");
  return s;
}

// "<digits>.json" -> id; 0 if the name does not match.
EntityId id_from_filename(const fs::path& p) {
  if (p.extension() != ".json") return kNoEntity;
  const std::string stem = p.stem().string();
  if (stem.empty() || stem.size() > 19 || !std::all_of(stem.begin(), stem.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return kNoEntity;
  return std::stoull(stem);
}

// Not a symlink/junction/other reparse point: a plain file, a plain folder, or absent.
bool plain_or_absent(const fs::path& p, fs::file_type want) {
  std::error_code ec;
  const fs::file_type t = fs::symlink_status(p, ec).type();
  if (t == fs::file_type::not_found) return true;
  return !ec && t == want;
}

std::string rel_name(const fs::path& p) {
  return p.parent_path().filename().generic_string() + "/" + p.filename().generic_string();
}

}  // namespace

std::string SceneIoError::text() const { return file.empty() ? message : file + ": " + message; }

json entity_to_json(const Entity& e) {
  return json{{"id", e.id},
              {"name", e.name},
              {"parent", e.parent},
              {"tags", e.tags},
              {"components", components_to_json(e)}};
}

bool entity_from_json(const json& j, Entity& out, std::string& error) {
  if (!validate_schema(entity_file_schema(), j, error, "entity")) return false;
  Entity e;
  e.id = j.at("id").get<EntityId>();
  e.name = j.at("name").get<std::string>();
  e.parent = j.value("parent", kNoEntity);
  if (j.contains("tags")) e.tags = j.at("tags").get<std::vector<std::string>>();
  if (j.contains("components") && !apply_components_json(e, j.at("components"), error)) return false;
  out = std::move(e);
  return true;
}

bool read_json_file(const fs::path& file, json& out, std::string& error) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec) {
    error = "cannot read: " + ec.message();
    return false;
  }
  if (size > kMaxFileBytes) {
    error = "file too large (" + std::to_string(size) + " bytes)";
    return false;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    error = "cannot open";
    return false;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  // Nesting is capped while parsing: dump(), ==, and the schema check recurse,
  // and a 16 MB file of "[[[[..." would overflow the stack.
  struct TooDeep {};
  try {
    out = json::parse(ss.str(), [](int depth, json::parse_event_t, json&) {
      if (depth > kMaxJsonDepth) throw TooDeep{};
      return true;
    });
  } catch (const TooDeep&) {
    out = nullptr;
    error = "JSON nests deeper than " + std::to_string(kMaxJsonDepth) + " levels";
    return false;
  } catch (const json::exception& ex) {
    error = std::string("invalid JSON: ") + ex.what();
    return false;
  }
  return true;
}

bool write_text_if_changed(const fs::path& file, const std::string& text, std::string& error) {
  std::error_code ec;
  if (!plain_or_absent(file, fs::file_type::regular)) {
    error = "refusing to write " + file.filename().string() + ": it is a link or not a regular file";
    return false;
  }
  if (fs::exists(file, ec) && fs::file_size(file, ec) == text.size()) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str() == text) return true;
  }
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (!out) {
    error = "cannot write " + file.string();
    return false;
  }
  return true;
}

bool save_scene_folder(const Scene& scene, const fs::path& dir, std::string& error) {
  std::error_code ec;
  const fs::path ents = dir / "entities";
  if (!plain_or_absent(dir, fs::file_type::directory) || !plain_or_absent(ents, fs::file_type::directory)) {
    error = "refusing to save into " + ents.string() + ": the scene folder or entities/ is a link or junction";
    return false;
  }
  fs::create_directories(ents, ec);
  if (ec) {
    error = "cannot create " + ents.string() + ": " + ec.message();
    return false;
  }
  const json header{{"format", kSceneFormat}, {"version", kSceneVersion}, {"name", scene.name}, {"next_id", scene.next_id()}};
  if (!write_text_if_changed(dir / "scene.json", header.dump(2) + "\n", error)) return false;
  for (const auto& [id, e] : scene.entities()) {
    if (!write_text_if_changed(ents / (std::to_string(id) + ".json"), entity_to_json(e).dump(2) + "\n", error))
      return false;
  }
  // Remove files of entities that no longer exist (only "<id>.json" files).
  for (const auto& f : fs::directory_iterator(ents, ec)) {
    const EntityId id = id_from_filename(f.path());
    if (id != kNoEntity && !scene.find(id) && plain_or_absent(f.path(), fs::file_type::regular)) fs::remove(f.path(), ec);
  }
  return true;
}

bool load_scene_folder(const fs::path& dir, Scene& out, SceneIoError& error) {
  error = {};
  std::string err;
  json header;
  const fs::path header_file = dir / "scene.json";
  if (!fs::is_regular_file(header_file)) {
    error = {header_file.generic_string(), "scene.json not found (not a scene folder)"};
    return false;
  }
  if (!read_json_file(header_file, header, err) || !validate_schema(scene_file_schema(), header, err, "scene")) {
    error = {"scene.json", err};
    return false;
  }

  // Read every "<id>.json" in a stable (id) order.
  struct Loaded {
    Entity e;
    std::string file;
  };
  std::map<EntityId, Loaded> loaded;
  std::error_code ec;
  const fs::path ents = dir / "entities";
  if (!plain_or_absent(ents, fs::file_type::directory)) {
    error = {"entities", "is a link or junction (scene files must live inside the project folder)"};
    return false;
  }
  if (fs::is_directory(ents)) {
    for (const auto& f : fs::directory_iterator(ents, ec)) {
      if (fs::symlink_status(f.path(), ec).type() != fs::file_type::regular) continue;  // no links
      const EntityId file_id = id_from_filename(f.path());
      if (file_id == kNoEntity) continue;  // not an entity file
      const std::string name = rel_name(f.path());
      if (loaded.size() >= kMaxEntities) {
        error = {name, "too many entities"};
        return false;
      }
      json j;
      Entity e;
      if (!read_json_file(f.path(), j, err) || !entity_from_json(j, e, err)) {
        error = {name, err};
        return false;
      }
      if (e.id != file_id) {
        error = {name, "id " + std::to_string(e.id) + " does not match the file name"};
        return false;
      }
      loaded.emplace(e.id, Loaded{std::move(e), name});
    }
    if (ec) {
      error = {"entities", "cannot list: " + ec.message()};
      return false;
    }
  }

  // Parents must exist.
  for (const auto& [id, l] : loaded) {
    if (l.e.parent != kNoEntity && !loaded.count(l.e.parent)) {
      error = {l.file, "parent " + std::to_string(l.e.parent) + " not found"};
      return false;
    }
  }
  // No parent cycles (0 = unvisited, 1 = on current path, 2 = done). Also computes depth.
  std::map<EntityId, int> state;
  std::map<EntityId, std::size_t> depth;
  for (const auto& [start, l0] : loaded) {
    std::vector<EntityId> path;
    EntityId cur = start;
    while (cur != kNoEntity && state[cur] == 0) {
      state[cur] = 1;
      path.push_back(cur);
      cur = loaded.at(cur).e.parent;
    }
    if (cur != kNoEntity && state[cur] == 1) {
      std::string chain;
      const auto first = std::find(path.begin(), path.end(), cur);
      for (auto it = first; it != path.end(); ++it) chain += std::to_string(*it) + " -> ";
      chain += std::to_string(cur);
      error = {loaded.at(cur).file, "parent cycle: " + chain};
      return false;
    }
    std::size_t d = cur == kNoEntity ? 0 : depth[cur] + 1;
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
      if (d >= kMaxHierarchyDepth) {
        error = {loaded.at(*it).file, "hierarchy too deep: at most " + std::to_string(kMaxHierarchyDepth) +
                                          " levels of parents"};
        return false;
      }
      depth[*it] = d++;
      state[*it] = 2;
    }
  }

  // Build into a fresh scene, parents first; swap in only on success.
  std::vector<EntityId> order;
  order.reserve(loaded.size());
  for (const auto& [id, l] : loaded) order.push_back(id);
  std::stable_sort(order.begin(), order.end(), [&](EntityId a, EntityId b) { return depth[a] < depth[b]; });
  Scene scene;
  scene.name = header.value("name", std::string("main"));
  for (EntityId id : order) {
    if (!scene.insert(loaded.at(id).e, &err)) {
      error = {loaded.at(id).file, err};
      return false;
    }
  }
  scene.set_next_id(header.value("next_id", EntityId{1}));
  out = std::move(scene);
  return true;
}

}  // namespace d3
