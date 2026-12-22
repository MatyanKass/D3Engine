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
// One entity / scene.json is a few hundred bytes; 1 MB leaves room for big tag
// lists while keeping a hostile file from costing seconds of parsing.
constexpr std::uintmax_t kMaxEntityFileBytes = 1u * 1024u * 1024u;
constexpr std::uintmax_t kMaxSceneBytes = 256u * 1024u * 1024u;  // all entity files together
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

// Paths as UTF-8 for messages. path::string() converts to the ANSI code page and
// throws on Windows for names outside it (emoji, CJK on a Cyrillic system...).
std::string u8s(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}

// "<digits>.json" -> id; 0 if the name is not digits. `canonical` (optional) =
// the name is exactly what save_scene_folder writes for that id ("7.json", not
// "007.json" or "7.JSON").
EntityId id_from_filename(const fs::path& p, bool* canonical = nullptr) {
  if (canonical) *canonical = false;
  const std::string ext = u8s(p.extension());
  if (ext.size() != 5 || ext[0] != '.' || (ext[1] | 0x20) != 'j' || (ext[2] | 0x20) != 's' || (ext[3] | 0x20) != 'o' ||
      (ext[4] | 0x20) != 'n')
    return kNoEntity;
  const std::string stem = u8s(p.stem());
  if (stem.empty() || stem.size() > 19 || !std::all_of(stem.begin(), stem.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return kNoEntity;
  const EntityId id = std::stoull(stem);
  if (canonical) *canonical = ext == ".json" && stem == std::to_string(id);
  return id;
}

// Not a symlink/junction/other reparse point: a plain file, a plain folder, or absent.
bool plain_or_absent(const fs::path& p, fs::file_type want) {
  std::error_code ec;
  const fs::file_type t = fs::symlink_status(p, ec).type();
  if (t == fs::file_type::not_found) return true;
  return !ec && t == want;
}

std::string rel_name(const fs::path& p) {
  return u8s(p.parent_path().filename()) + "/" + u8s(p.filename());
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

bool read_json_file(const fs::path& file, json& out, std::string& error, std::uintmax_t max_bytes) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec) {
    error = "cannot read: " + ec.message();
    return false;
  }
  if (size > std::min(max_bytes, kMaxFileBytes)) {
    error = "file too large (" + std::to_string(size) + " bytes, at most " +
            std::to_string(std::min(max_bytes, kMaxFileBytes)) + ")";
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
    error = "refusing to write " + u8s(file.filename()) + ": it is a link or not a regular file";
    return false;
  }
  if (fs::exists(file, ec) && fs::file_size(file, ec) == text.size()) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str() == text) return true;
  }
  // Write next to the file and rename over it: a crash or a full disk leaves the old
  // file intact instead of a half-written one.
  fs::path tmp = file;
  tmp += ".kinex-tmp";
  if (!plain_or_absent(tmp, fs::file_type::regular)) {
    error = "refusing to write " + u8s(tmp.filename()) + ": it is a link or not a regular file";
    return false;
  }
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) {
      fs::remove(tmp, ec);
      error = "cannot write " + u8s(file);
      return false;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) {
    fs::remove(tmp, ec);
    error = "cannot replace " + u8s(file) + ": " + ec.message();
    return false;
  }
  return true;
}

bool save_scene_folder(const Scene& scene, const fs::path& dir, std::string& error) {
  std::error_code ec;
  const fs::path ents = dir / "entities";
  if (!plain_or_absent(dir, fs::file_type::directory) || !plain_or_absent(ents, fs::file_type::directory)) {
    error = "refusing to save into " + u8s(ents) + ": the scene folder or entities/ is a link or junction";
    return false;
  }
  fs::create_directories(ents, ec);
  if (ec) {
    error = "cannot create " + u8s(ents) + ": " + ec.message();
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
    // Also "007.json" next to a live entity 7: the loader refuses such a folder.
    const bool stale = id != kNoEntity && (!scene.find(id) || u8s(f.path().stem()) != std::to_string(id));
    if (stale && plain_or_absent(f.path(), fs::file_type::regular)) fs::remove(f.path(), ec);
  }
  // 2D+ layers: a file only when something differs from the defaults, so plain 2D scenes stay as they were.
  const fs::path layers_file = dir / "layers.json";
  if (scene.layers.is_default()) {
    if (fs::is_regular_file(layers_file, ec) && plain_or_absent(layers_file, fs::file_type::regular))
      fs::remove(layers_file, ec);
  } else if (!write_text_if_changed(layers_file, layers_to_json(scene.layers).dump(2) + "\n", error)) {
    return false;
  }
  return true;
}

bool load_scene_folder(const fs::path& dir, Scene& out, SceneIoError& error) {
  error = {};
  std::string err;
  json header;
  const fs::path header_file = dir / "scene.json";
  std::error_code ec;
  if (!fs::is_regular_file(header_file, ec)) {
    error = {u8s(header_file), "scene.json not found (not a scene folder)"};
    return false;
  }
  if (!read_json_file(header_file, header, err, kMaxEntityFileBytes) || !validate_schema(scene_file_schema(), header, err, "scene")) {
    error = {"scene.json", err};
    return false;
  }

  // Read every "<id>.json" in a stable (id) order.
  struct Loaded {
    Entity e;
    std::string file;
  };
  std::map<EntityId, Loaded> loaded;
  std::uintmax_t total_bytes = 0;
  const fs::path ents = dir / "entities";
  if (!plain_or_absent(ents, fs::file_type::directory)) {
    error = {"entities", "is a link or junction (scene files must live inside the project folder)"};
    return false;
  }
  if (fs::is_directory(ents, ec)) {
    // Non-throwing iteration: a range-for would use the throwing operator++.
    fs::directory_iterator it(ents, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const fs::directory_entry& f = *it;
      std::error_code fec;
      if (fs::symlink_status(f.path(), fec).type() != fs::file_type::regular) continue;  // no links
      bool canonical = false;
      const EntityId file_id = id_from_filename(f.path(), &canonical);
      const std::string name = rel_name(f.path());
      if (file_id == kNoEntity) {
        // Digits-only name that is not an id ("0.json", "000.json", too long): refuse
        // rather than drop an entity silently. Other files are not entity files.
        const std::string stem = u8s(f.path().stem());
        if (!stem.empty() && std::all_of(stem.begin(), stem.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
            id_from_filename(fs::path("1" + u8s(f.path().extension()))) != kNoEntity) {
          error = {name, "not a valid entity file name (expected <id>.json with id >= 1)"};
          return false;
        }
        continue;
      }
      const std::string want = std::to_string(file_id) + ".json";
      if (const auto dup = loaded.find(file_id); dup != loaded.end()) {
        error = {name, "duplicate entity id " + std::to_string(file_id) + ": also in " + dup->second.file};
        return false;
      }
      if (!canonical) {
        // Same answer whichever of the two the directory lists first.
        if (u8s(f.path().stem()) != std::to_string(file_id) && fs::exists(ents / want, fec))
          error = {name, "duplicate entity id " + std::to_string(file_id) + ": also in " + rel_name(ents / want)};
        else
          error = {name, "entity file name must be exactly " + want + " (no leading zeros, lower-case extension)"};
        return false;
      }
      if (loaded.size() >= kMaxEntities) {
        error = {name, "too many entities"};
        return false;
      }
      const std::uintmax_t bytes = fs::file_size(f.path(), fec);
      total_bytes += fec ? 0 : bytes;  // unreadable: read_json_file reports it
      if (total_bytes > kMaxSceneBytes) {
        error = {name, "scene too large (entity files over " + std::to_string(kMaxSceneBytes >> 20) + " MB)"};
        return false;
      }
      json j;
      Entity e;
      if (!read_json_file(f.path(), j, err, kMaxEntityFileBytes) || !entity_from_json(j, e, err)) {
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
  if (const fs::path layers_file = dir / "layers.json"; fs::is_regular_file(layers_file, ec)) {
    json lj;
    if (!read_json_file(layers_file, lj, err, kMaxEntityFileBytes) || !layers_from_json(lj, scene.layers, err)) {
      error = {"layers.json", err};
      return false;
    }
  }
  out = std::move(scene);
  return true;
}

}  // namespace d3
