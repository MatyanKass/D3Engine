// Fuzz-ish robustness tests (seeded, deterministic): random and mutated scene
// folders fed to the loader, random and mutated JSON-RPC messages fed to the MCP
// server in-process. Nothing may crash, throw, or take longer than 2 s, and the
// loader/server must keep working afterwards.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/paths.h"
#include "core/rng.h"
#include "mcp/server_stdio.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;
using namespace d3::mcp;

namespace {

constexpr int kIterations = 2000;
constexpr double kMaxSeconds = 2.0;

struct TempDir {
  fs::path path;
  explicit TempDir(const char* tag) {
    Rng rng(static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / (std::string("kinex_fuzz_") + tag + "_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

void write_file(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f << text;
}

struct Fuzzer {
  Rng rng;
  explicit Fuzzer(std::uint64_t seed) : rng(seed) {}

  std::uint32_t below(std::uint32_t n) { return n ? rng.next_u32() % n : 0; }
  bool chance(int percent) { return int(below(100)) < percent; }

  std::string random_string(std::size_t max_len) {
    static const char* kPieces[] = {"..",   "/",      "\\",  "C:",    "NUL",  "con.txt", "\x01", "\xff", "\xc3\xa9",
                                    "%s",   "{",      "}",   "[",     "\"",   "\\u0000", "a",    "main", "Transform2D",
                                    "pos",  "parent", "id",  "Sprite", "1e309", "-0",    " ",    "\n"};
    std::string s;
    const std::size_t n = below(std::uint32_t(max_len) + 1);
    while (s.size() < n) {
      if (chance(50)) s += kPieces[below(std::size(kPieces))];
      else s.push_back(static_cast<char>(below(256)));
    }
    return s;
  }

  json random_number() {
    switch (below(10)) {
      case 0: return 0;
      case 1: return -1;
      case 2: return 1e308;
      case 3: return -1e308;
      case 4: return std::uint64_t(18446744073709551615ull);
      case 5: return std::int64_t(-9223372036854775807ll - 1);
      case 6: return 2147483648.0;
      case 7: return 1e-320;
      case 8: return double(int(below(2000)) - 1000) / 7.0;
      default: return int(below(100));
    }
  }

  json random_value(int depth) {
    const std::uint32_t k = depth > 6 ? below(5) : below(8);
    switch (k) {
      case 0: return nullptr;
      case 1: return chance(50);
      case 2:
      case 3: return random_number();
      case 4: return random_string(chance(2) ? 4000 : 24);
      case 5: {
        json a = json::array();
        const std::uint32_t n = chance(2) ? 64 : below(5);
        for (std::uint32_t i = 0; i < n; ++i) a.push_back(random_value(depth + 1));
        return a;
      }
      default: {
        json o = json::object();
        const std::uint32_t n = below(6);
        static const char* kKeys[] = {"id",   "name",  "parent", "tags",       "components", "Transform2D", "pos",
                                      "rot",  "scale", "Sprite", "RigidBody2D", "Light2D",   "path",        "n",
                                      "seed", "steps", "action", "params",     "entity",     "image",       "format"};
        for (std::uint32_t i = 0; i < n; ++i)
          o[chance(80) ? kKeys[below(std::size(kKeys))] : random_string(8)] = random_value(depth + 1);
        return o;
      }
    }
  }

  json deep_value(int levels) {
    json v = 1;
    for (int i = 0; i < levels; ++i) v = chance(50) ? json::array({v}) : json{{"a", v}};
    return v;
  }

  // Replaces/deletes/adds a random node somewhere in j.
  void mutate_tree(json& j, int depth = 0) {
    if ((j.is_object() || j.is_array()) && !j.empty() && depth < 12 && chance(70)) {
      if (j.is_object()) {
        auto it = j.begin();
        std::advance(it, below(std::uint32_t(j.size())));
        if (chance(15)) {
          j.erase(it.key());
          return;
        }
        mutate_tree(it.value(), depth + 1);
      } else {
        mutate_tree(j[below(std::uint32_t(j.size()))], depth + 1);
      }
      return;
    }
    if (j.is_object() && chance(30)) {
      j[random_string(6)] = random_value(depth);
      return;
    }
    j = chance(5) ? deep_value(int(below(300))) : random_value(depth);
  }

  // Byte-level damage of a serialized document.
  void mutate_bytes(std::string& s) {
    const int ops = 1 + int(below(4));
    for (int i = 0; i < ops && !s.empty(); ++i) {
      const std::size_t at = below(std::uint32_t(s.size()));
      switch (below(5)) {
        case 0: s[at] = static_cast<char>(below(256)); break;
        case 1: s.erase(at, below(16) + 1); break;
        case 2: s.insert(at, random_string(12)); break;
        case 3: s.resize(at); break;  // truncation
        default: s.insert(at, std::string(below(64) + 1, "[{\"0,:"[below(6)])); break;
      }
    }
  }

  std::string mutated(const json& base) {
    json j = base;
    const int n = 1 + int(below(3));
    for (int i = 0; i < n; ++i) mutate_tree(j);
    std::string s = j.dump(-1, ' ', false, json::error_handler_t::replace);
    if (chance(35)) mutate_bytes(s);
    return s;
  }
};

const fs::path kTemplateScene = fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty" / "scenes" / "main";

}  // namespace

TEST_CASE("fuzz_scene_loader_no_crash") {
  // Corpus: the template scene (all component kinds it uses).
  const json scene_base = json::parse(read_file(kTemplateScene / "scene.json"));
  std::vector<json> entity_base;
  for (const auto& e : fs::directory_iterator(kTemplateScene / "entities"))
    entity_base.push_back(json::parse(read_file(e.path())));
  REQUIRE(!entity_base.empty());

  TempDir t("scene");
  Fuzzer fz(0x5CE11E5u);
  int loaded = 0, rejected = 0;
  double worst = 0.0;
  for (int it = 0; it < kIterations; ++it) {
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(t.path / "s" / "entities", ec)) fs::remove(f.path(), ec);
    fs::create_directories(t.path / "s" / "entities", ec);
    write_file(t.path / "s" / "scene.json", fz.chance(30) ? fz.mutated(scene_base) : scene_base.dump());
    const int files = 1 + int(fz.below(5));
    for (int f = 0; f < files; ++f) {
      const json& base = entity_base[fz.below(std::uint32_t(entity_base.size()))];
      std::string text = fz.chance(85) ? fz.mutated(base) : base.dump();
      std::string name = base.contains("id") ? base["id"].dump() : "1";
      if (fz.chance(10)) {
        // Non-ANSI names (emoji, Cyrillic), too-big ids, leading zeros, signs.
        static const char* kOdd[] = {"x", "\xF0\x9F\x8E\xAE", "\xD1\x81\xD1\x86\xD0\xB5\xD0\xBD\xD0\xB0", "007",
                                     "18446744073709551616", "-1", "1 "};
        name = fz.chance(40) ? std::to_string(fz.below(100)) : std::string(kOdd[fz.below(std::size(kOdd))]);
      }
      const std::string file = name + ".json";
      write_file(t.path / "s" / "entities" / fs::path(std::u8string(file.begin(), file.end())), text);
    }

    Scene s;
    SceneIoError io;
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    CHECK_NOTHROW(ok = load_scene_folder(t.path / "s", s, io));
    const double dt = seconds_since(t0);
    worst = std::max(worst, dt);
    CHECK_MESSAGE(dt < kMaxSeconds, "iteration ", it, " took ", dt, " s");
    if (dt >= kMaxSeconds / 4) {  // keep the input for a repro
      const fs::path keep = fs::temp_directory_path() / ("kinex_fuzz_slow_scene_" + std::to_string(it));
      fs::remove_all(keep, ec);
      fs::copy(t.path / "s", keep, fs::copy_options::recursive, ec);
      MESSAGE("slow input (", dt, " s) kept in ", keep.string());
    }
    if (ok) {
      ++loaded;
      // A scene that loaded must be usable: transforms and a save roundtrip.
      for (const auto& [id, e] : s.entities()) (void)s.world_transform(id);
      std::string err;
      CHECK_NOTHROW((void)save_scene_folder(s, t.path / "saved", err));
    } else {
      ++rejected;
      CHECK_FALSE(io.text().empty());
    }

    // In-memory path too (no files): the entity parser on its own.
    Entity e;
    std::string err;
    json j = json::parse(fz.mutated(entity_base[0]), nullptr, false);
    if (!j.is_discarded()) CHECK_NOTHROW((void)entity_from_json(j, e, err));
  }
  MESSAGE("scene fuzz: ", loaded, " loaded, ", rejected, " rejected, worst ", worst, " s");
  CHECK(rejected > 0);

  // Still works on the real thing afterwards.
  Scene s;
  SceneIoError io;
  CHECK_MESSAGE(load_scene_folder(kTemplateScene, s, io), io.text());
  CHECK(s.size() == entity_base.size());
}

TEST_CASE("fuzz_mcp_no_crash") {
  TempDir t("mcp");
  McpOptions o;
  o.project_dir = t.path;
  McpServer server(o);
  std::string err;
  REQUIRE_MESSAGE(server.start(err), err);

  auto rpc = [&](const json& msg) { return server.handle_message(msg.dump()); };
  REQUIRE(!rpc(json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                    {"params", {{"protocolVersion", kLatestProtocol}, {"capabilities", json::object()}}}})
               .empty());
  // A project so scene/file tools have something to work on.
  const std::string created = rpc(json{{"jsonrpc", "2.0"},
                                       {"id", 2},
                                       {"method", "tools/call"},
                                       {"params", {{"name", "project_create"}, {"arguments", {{"path", "."}}}}}});
  REQUIRE(!created.empty());

  std::vector<std::string> tool_names;
  for (const ToolDef& d : server.tools().tools) tool_names.push_back(d.name);
  REQUIRE(!tool_names.empty());
  static const char* kMethods[] = {"initialize", "ping", "tools/list", "tools/call", "tools/call", "tools/call",
                                   "notifications/initialized", "resources/list", "", "tools/call\x01"};

  Fuzzer fz(0x3C9F00Du);
  double worst = 0.0;
  int replies = 0;
  for (int it = 0; it < kIterations; ++it) {
    std::string line;
    const std::uint32_t kind = fz.below(10);
    if (kind == 0) {
      line = fz.random_string(200);  // garbage
    } else {
      json msg = json::object();
      if (fz.chance(95)) msg["jsonrpc"] = fz.chance(95) ? json("2.0") : fz.random_value(3);
      if (fz.chance(85)) msg["id"] = fz.chance(80) ? json(it) : fz.random_value(3);
      msg["method"] = fz.chance(95) ? json(kMethods[fz.below(std::size(kMethods))]) : fz.random_value(3);
      json params = json::object();
      if (msg["method"] == "tools/call") {
        params["name"] = fz.chance(90) ? json(tool_names[fz.below(std::uint32_t(tool_names.size()))])
                                       : fz.random_value(3);
        json args = fz.random_value(0);
        if (fz.chance(70) && !args.is_object()) args = json::object();
        if (fz.chance(50)) fz.mutate_tree(args);
        params["arguments"] = args;
      } else if (fz.chance(50)) {
        params = fz.random_value(0);
      }
      if (fz.chance(90)) msg["params"] = params;
      line = msg.dump(-1, ' ', false, json::error_handler_t::replace);
      if (kind == 1) fz.mutate_bytes(line);
      if (kind == 2) line = fz.deep_value(int(fz.below(400))).dump();
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::string reply;
    CHECK_NOTHROW(reply = server.handle_message(line));
    const double dt = seconds_since(t0);
    worst = std::max(worst, dt);
    CHECK_MESSAGE(dt < kMaxSeconds, "message ", it, " took ", dt, " s");
    if (!reply.empty()) {
      ++replies;
      const json r = json::parse(reply, nullptr, false);
      CHECK_MESSAGE(!r.is_discarded(), "reply is not JSON for message ", it);
      if (!r.is_discarded()) CHECK(r.value("jsonrpc", "") == "2.0");
    }
  }
  MESSAGE("mcp fuzz: ", replies, " replies, worst ", worst, " s");

  // The server keeps working.
  const json pong = json::parse(rpc(json{{"jsonrpc", "2.0"}, {"id", 99999}, {"method", "ping"}}));
  CHECK(pong.contains("result"));
  const json list = json::parse(rpc(json{{"jsonrpc", "2.0"}, {"id", 100000}, {"method", "tools/list"}}));
  REQUIRE(list.contains("result"));
  CHECK(list["result"]["tools"].size() == tool_names.size());
  const json desc = json::parse(rpc(json{{"jsonrpc", "2.0"},
                                         {"id", 100001},
                                         {"method", "tools/call"},
                                         {"params", {{"name", "describe"}, {"arguments", json::object()}}}}));
  CHECK(desc.contains("result"));
}

// Q3 (review): random paths built from the pieces that break path sandboxes. Whatever
// resolve_inside accepts must really be inside the root once every link is followed.
TEST_CASE("fuzz_resolve_inside_never_leaves_root") {
  TempDir t("paths");
  const fs::path root = t.path / "root";
  const fs::path outside = t.path / "outside";
  fs::create_directories(root / "inner" / "deep");
  fs::create_directories(outside / "target");
  std::ofstream(outside / "secret.txt") << "SECRET";
  std::error_code ec;
  fs::create_directory_symlink(outside, root / "link", ec);  // leads out
  const bool links = !ec;
  fs::create_directory_symlink(root / "inner", root / "inlink", ec);  // stays inside
  fs::create_symlink(outside / "secret.txt", root / "inner" / "filelink", ec);
  fs::create_directory_symlink(fs::path("..") / ".." / "outside", root / "inner" / "rel", ec);
  if (!links) MESSAGE("symlinks cannot be created here; only the lexical rules are fuzzed");
  const fs::path canon_root = fs::canonical(root);

  const char* const parts[] = {"..",   ".",       "inner", "deep",  "link",   "inlink", "filelink", "rel",  "nope",
                               "missing", "target", "secret.txt", "a b", "x.",  ".. ",    "...",   "C:",   "NUL",
                               "",     "con.txt", "\xD0\xB6", "outside"};
  const char* const seps[] = {"/", "/", "/", "\\", "//", "/./"};
  Rng rng(0xD3F0221u);
  int accepted = 0, rejected = 0;
  for (int i = 0; i < 20000; ++i) {
    std::string p;
    const int n = 1 + static_cast<int>(rng.next_u32() % 6);
    for (int k = 0; k < n; ++k) {
      if (k) p += seps[rng.next_u32() % std::size(seps)];
      p += parts[rng.next_u32() % std::size(parts)];
    }
    fs::path out;
    std::string err;
    if (!resolve_inside(root, p, out, err)) {
      ++rejected;
      CHECK_MESSAGE(!err.empty(), p);
      continue;
    }
    ++accepted;
    // Follow everything that exists; the rest of the path is appended as is.
    const fs::path real = fs::weakly_canonical(out, ec);
    REQUIRE_MESSAGE(!ec, p);
    const fs::path rel = real.lexically_relative(canon_root);
    const bool inside = !rel.empty() && *rel.begin() != "..";
    CHECK_MESSAGE(inside, p << " -> " << real.string());
    CHECK_MESSAGE(p.find('\\') == std::string::npos, p);
    CHECK_MESSAGE(p.find(':') == std::string::npos, p);
    std::ifstream f(out, std::ios::binary);  // and it must not open the file outside
    std::string text;
    if (f) std::getline(f, text);
    CHECK_MESSAGE(text != "SECRET", p);
  }
  MESSAGE("path fuzz: " << accepted << " accepted, " << rejected << " rejected");
  CHECK(accepted > 500);
  CHECK(rejected > 500);
}
