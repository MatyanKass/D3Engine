// MCP server tests: JSON-RPC framing, handshake, tool generation, tool calls,
// path confinement, robustness against bad input, and an end-to-end run of
// `kinex --mcp` over pipes.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "commands/registry.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/rng.h"
#include "mcp/runtime.h"
#include "mcp/server_stdio.h"
#include "mcp/tools_from_registry.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;
using namespace d3::mcp;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_mcp_test_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

json req(int id, const std::string& method, json params = json::object()) {
  return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

json call_req(int id, const std::string& tool, json args = json::object()) {
  return req(id, "tools/call", json{{"name", tool}, {"arguments", std::move(args)}});
}

// Sends one message and parses the single reply (null json when there is none).
json send(McpServer& s, const json& msg) {
  const std::string out = s.handle_message(msg.dump());
  if (out.empty()) return json();
  return json::parse(out);
}

json send_raw(McpServer& s, const std::string& line) {
  const std::string out = s.handle_message(line);
  if (out.empty()) return json();
  return json::parse(out);
}

std::string tool_text(const json& reply) {
  REQUIRE(reply.contains("result"));
  const json& content = reply["result"]["content"];
  REQUIRE(content.is_array());
  REQUIRE(!content.empty());
  return content[0].value("text", std::string());
}

bool tool_error(const json& reply) { return reply.at("result").value("isError", false); }

struct Fixture {
  TempDir dir;
  McpServer server;
  explicit Fixture(McpOptions o = {}, IMcpRuntime* rt = nullptr) : server(with_dir(o), rt) {
    std::string err;
    REQUIRE_MESSAGE(server.start(err), err);
  }
  McpOptions with_dir(McpOptions o) {
    o.project_dir = dir.path;
    return o;
  }
};

// 1x1 RGBA PNG.
const unsigned char kTinyPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
    0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0, 0x1F, 0x00, 0x05, 0x00, 0x01, 0xFF,
    0x89, 0x99, 0x3D, 0x1D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};

struct FakeRuntime : IMcpRuntime {
  int stepped = 0;
  Result screenshot_png(Context&, const json&, std::vector<std::uint8_t>& png) override {
    png.assign(std::begin(kTinyPng), std::end(kTinyPng));
    return Result::success();
  }
  Result step(Context&, int n) override {
    stepped += n;
    return Result::success(json{{"text", "stepped " + std::to_string(n)}});
  }
  Result predict(Context&, int n) override { return Result::success(json{{"steps", n}, {"contacts", json::array()}}); }
};

std::string b64decode(const std::string& in) {
  static const std::string tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = -8;
  for (char c : in) {
    if (c == '=') break;
    const auto pos = tbl.find(c);
    if (pos == std::string::npos) continue;
    val = (val << 6) + static_cast<int>(pos);
    bits += 6;
    if (bits >= 0) {
      out.push_back(static_cast<char>((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return out;
}

}  // namespace

TEST_CASE("initialize_handshake") {
  Fixture f;
  json r = send(f.server, req(1, "initialize",
                              json{{"protocolVersion", "2025-06-18"},
                                   {"capabilities", json::object()},
                                   {"clientInfo", {{"name", "test"}, {"version", "1"}}}}));
  CHECK(r["jsonrpc"] == "2.0");
  CHECK(r["id"] == 1);
  CHECK(r["result"]["protocolVersion"] == "2025-06-18");
  CHECK(r["result"]["serverInfo"]["name"] == "kinex");
  CHECK(r["result"]["capabilities"].contains("tools"));
  CHECK(r["result"]["instructions"].get<std::string>().find("guide") != std::string::npos);

  // Older supported version is echoed; an unknown one gets our latest.
  r = send(f.server, req(2, "initialize", json{{"protocolVersion", "2024-11-05"}}));
  CHECK(r["result"]["protocolVersion"] == "2024-11-05");
  r = send(f.server, req(3, "initialize", json{{"protocolVersion", "1999-01-01"}}));
  CHECK(r["result"]["protocolVersion"] == "2025-06-18");

  // Notifications get no reply.
  CHECK(send(f.server, json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}).is_null());
  r = send(f.server, req(4, "ping"));
  CHECK(r["result"] == json::object());
  // String ids are echoed.
  r = send(f.server, json{{"jsonrpc", "2.0"}, {"id", "abc"}, {"method", "ping"}});
  CHECK(r["id"] == "abc");
}

TEST_CASE("tools_list_contains_all_commands") {
  Fixture f;
  const json r = send(f.server, req(1, "tools/list"));
  const json& tools = r.at("result").at("tools");
  REQUIRE(tools.is_array());

  std::set<std::string> names, covered;
  const std::regex name_re("^[A-Za-z0-9_-]{1,64}$");
  for (const json& t : tools) {
    const std::string n = t.at("name");
    CAPTURE(n);
    CHECK(std::regex_match(n, name_re));
    CHECK(names.insert(n).second);  // unique
    CHECK(t.at("inputSchema").at("type") == "object");
    CHECK(!t.at("description").get<std::string>().empty());
    if (t.contains("_meta") && t["_meta"].contains("kinex/command")) covered.insert(t["_meta"]["kinex/command"]);
  }
  for (const CommandDesc* d : f.server.registry().list()) {
    CAPTURE(d->name);
    CHECK(covered.count(d->name) == 1);
  }
  for (const char* meta : {"guide", "describe", "query", "screenshot", "playtest_step", "predict", "why", "undo", "redo",
                           "logs_read"}) {
    CAPTURE(meta);
    CHECK(names.count(meta) == 1);
  }
  CHECK(names.count("scene_create_entity") == 1);
  CHECK(names.count("project_open") == 1);
}

TEST_CASE("tools_grouped_mode_when_over_threshold") {
  McpOptions o;
  o.group_threshold = 1;  // force grouped tools
  Fixture f(o);
  const json tools = send(f.server, req(1, "tools/list"))["result"]["tools"];
  bool has_scene = false;
  for (const json& t : tools) {
    if (t["name"] == "scene") {
      has_scene = true;
      const json& actions = t["inputSchema"]["properties"]["action"]["enum"];
      CHECK(std::find(actions.begin(), actions.end(), "create_entity") != actions.end());
      CHECK(t["description"].get<std::string>().find("create_entity") != std::string::npos);
    }
  }
  REQUIRE(has_scene);
  json r = send(f.server, call_req(2, "scene", json{{"action", "create_entity"}, {"params", {{"name", "Crate"}}}}));
  CHECK_FALSE(tool_error(r));
  r = send(f.server, call_req(3, "scene", json{{"action", "nope"}}));
  CHECK(tool_error(r));
  CHECK(tool_text(r).find("create_entity") != std::string::npos);  // lists valid actions
}

TEST_CASE("tool_call_scene_create_and_describe") {
  Fixture f;
  json r = send(f.server, call_req(1, "project_create", json{{"path", "."}, {"name", "Demo"}}));
  REQUIRE_MESSAGE(!tool_error(r), tool_text(r));
  CHECK(fs::exists(f.dir.path / "kinex.project.json"));

  r = send(f.server, call_req(2, "scene_create_entity",
                              json{{"name", "Crate"},
                                   {"components", {{"Transform2D", {{"pos", {3.0, 1.5}}}}}}}));
  REQUIRE_MESSAGE(!tool_error(r), tool_text(r));
  const json created = json::parse(tool_text(r));
  const std::uint64_t id = created.at("id");

  r = send(f.server, call_req(3, "describe"));
  REQUIRE(!tool_error(r));
  CHECK(tool_text(r).find("Crate") != std::string::npos);

  r = send(f.server, call_req(4, "query", json{{"name", "crate"}}));
  CHECK(json::parse(tool_text(r)).at("count") == 1);

  r = send(f.server, call_req(5, "why", json{{"entity", id}}));
  CHECK(tool_text(r).find("agent") != std::string::npos);

  r = send(f.server, call_req(6, "undo"));
  CHECK_FALSE(tool_error(r));
  r = send(f.server, call_req(7, "query", json{{"name", "crate"}}));
  CHECK(json::parse(tool_text(r)).at("count") == 0);
  r = send(f.server, call_req(8, "redo"));
  CHECK_FALSE(tool_error(r));
  CHECK(json::parse(tool_text(send(f.server, call_req(9, "query", json{{"name", "crate"}})))).at("count") == 1);

  // Schema violations come back as tool errors (visible to the model), not protocol errors.
  r = send(f.server, call_req(10, "scene_create_entity", json{{"name", 5}}));
  CHECK(tool_error(r));
  CHECK(tool_text(r).find("InvalidParams") != std::string::npos);

  r = send(f.server, call_req(11, "project_save"));
  CHECK_FALSE(tool_error(r));

  r = send(f.server, call_req(12, "logs_read", json{{"limit", 5}}));
  CHECK_FALSE(tool_error(r));

  r = send(f.server, call_req(13, "guide"));
  CHECK(tool_text(r).find("world-building") != std::string::npos);
  r = send(f.server, call_req(14, "guide", json{{"topic", "world-building"}}));
  CHECK(tool_text(r).find("stop") != std::string::npos);
  r = send(f.server, call_req(15, "guide", json{{"topic", "commands"}}));
  CHECK(tool_text(r).find("scene.create_entity") != std::string::npos);
  r = send(f.server, call_req(16, "guide", json{{"search", "screenshot"}}));
  CHECK_FALSE(tool_error(r));
}

TEST_CASE("server_opens_existing_project_on_start") {
  TempDir d;
  {
    McpOptions o;
    o.project_dir = d.path;
    McpServer s(o);
    std::string err;
    REQUIRE(s.start(err));
    REQUIRE(!tool_error(send(s, call_req(1, "project_create", json{{"path", "."}}))));
    REQUIRE(!tool_error(send(s, call_req(2, "scene_create_entity", json{{"name", "Keeper"}}))));
    REQUIRE(!tool_error(send(s, call_req(3, "project_save"))));
  }
  McpOptions o;
  o.project_dir = d.path;
  McpServer s(o);
  std::string err;
  REQUIRE(s.start(err));
  CHECK(json::parse(tool_text(send(s, call_req(1, "query", json{{"name", "keeper"}})))).at("count") == 1);
}

TEST_CASE("mcp_rejects_path_escape") {
  // The project sits one level inside this test's own temp folder, so every ".."
  // escape lands in a folder the test owns: nothing outside it (e.g. a stray
  // %TEMP%\b) can change the outcome, and nothing outside it is ever touched.
  TempDir sandbox;
  const fs::path proj = sandbox.path / "proj";
  fs::create_directories(proj / "inner");
  // Outside paths that EXIST must be refused exactly like missing ones (same code,
  // same text): the answer must not reveal what is outside the project.
  { std::ofstream(sandbox.path / "b", std::ios::binary) << "hi"; }
  fs::create_directories(sandbox.path / "existing_dir");
  McpOptions o;
  o.project_dir = proj;
  McpServer server(o);
  std::string start_err;
  REQUIRE_MESSAGE(server.start(start_err), start_err);
  for (const char* bad : {"..\\..\\Windows", "../escape", "a/../../b", "C:\\Windows", "C:foo", "/etc",
                          "\\\\server\\share\\x", "\\\\?\\C:\\Windows", "NUL", "inner/con.txt", "x:stream", "inner\\..\\..",
                          "../b", "../existing_dir", "inner/../../b"}) {
    CAPTURE(bad);
    for (const char* tool : {"project_open", "project_create"}) {
      CAPTURE(tool);
      const json r = send(server, call_req(1, tool, json{{"path", bad}}));
      CHECK(tool_error(r));
      CHECK(tool_text(r).find("PathOutsideProject") != std::string::npos);
    }
  }
  for (const auto& [present, missing] : {std::pair{"../b", "../missing_b"}, std::pair{"a/../../b", "a/../../missing_b"},
                                         std::pair{"../existing_dir", "../missing_dir"}}) {
    CAPTURE(present);
    for (const char* tool : {"project_open", "project_create"}) {
      CAPTURE(tool);
      std::string t1 = tool_text(send(server, call_req(1, tool, json{{"path", present}})));
      std::string t2 = tool_text(send(server, call_req(1, tool, json{{"path", missing}})));
      // Same text apart from the echoed path.
      const auto strip = [](std::string s, const std::string& p) {
        for (auto at = s.find(p); at != std::string::npos; at = s.find(p)) s.erase(at, p.size());
        return s;
      };
      CHECK(strip(t1, present) == strip(t2, missing));
    }
    fs::path out;
    std::string e1, e2;
    CHECK_FALSE(resolve_inside(proj, present, out, e1));
    CHECK_FALSE(resolve_inside(proj, missing, out, e2));
  }
  CHECK_FALSE(fs::exists(sandbox.path / "escape"));
  CHECK_FALSE(fs::exists(sandbox.path / "missing_b"));
  CHECK_FALSE(fs::exists(sandbox.path / "missing_dir"));
  std::error_code size_ec;
  CHECK(fs::file_size(sandbox.path / "b", size_ec) == 2);  // the existing file is left alone

  Fixture f;
  fs::create_directories(f.dir.path / "inner");

  // A symlink inside the project pointing outside must not be followed out.
  TempDir outside;
  std::error_code ec;
  fs::create_directory_symlink(outside.path, f.dir.path / "link", ec);
#ifdef _WIN32
  if (ec) {  // symlinks need a privilege; a directory junction does not (test-only helper process)
    const std::wstring cmd = L"cmd /c mklink /J \"" + (f.dir.path / "link").wstring() + L"\" \"" +
                             outside.path.wstring() + L"\" >NUL";
    if (_wsystem(cmd.c_str()) == 0 && fs::exists(f.dir.path / "link")) ec.clear();
  }
#endif
  if (!ec) {
    const json r = send(f.server, call_req(2, "project_create", json{{"path", "link/game"}}));
    CHECK(tool_error(r));
    CHECK(tool_text(r).find("PathOutsideProject") != std::string::npos);
    CHECK_FALSE(fs::exists(outside.path / "game"));
    // Regression: a missing folder + ".." in front of the link must not hide it
    // (weakly_canonical stops resolving links at the first missing component).
    for (const char* bad : {"nope/../link/game", "inner/../link/game", "./nope/.././link/game", "link/./game"}) {
      CAPTURE(bad);
      const json r2 = send(f.server, call_req(3, "project_create", json{{"path", bad}}));
      CHECK(tool_error(r2));
      CHECK(tool_text(r2).find("PathOutsideProject") != std::string::npos);
      fs::path out;
      std::string err;
      CHECK_FALSE(resolve_inside(f.dir.path, bad, out, err));
    }
    CHECK_FALSE(fs::exists(outside.path / "game"));
    // A dangling link is refused as well (writing through it would create its target).
    fs::create_symlink(outside.path / "not_there", f.dir.path / "dangling", ec);
    if (!ec) {
      fs::path out;
      std::string err;
      CHECK_FALSE(resolve_inside(f.dir.path, "dangling", out, err));
      CHECK_FALSE(resolve_inside(f.dir.path, "x/../dangling/file.txt", out, err));
    }
    // A link that stays inside the project is fine.
    fs::create_directory_symlink(f.dir.path / "inner", f.dir.path / "inlink", ec);
    if (!ec) {
      fs::path out;
      std::string err;
      CHECK(resolve_inside(f.dir.path, "inlink/a.txt", out, err));
    }
  } else {
    MESSAGE("symlink check skipped: cannot create symlinks here (" << ec.message() << ")");
  }

  // The server is still alive.
  CHECK(send(f.server, req(99, "ping"))["result"] == json::object());
}

TEST_CASE("mcp_start_refuses_bad_project_dir") {
  std::string err;
  {
    McpServer s(McpOptions{});
    CHECK_FALSE(s.start(err));
    CHECK(err.find("project") != std::string::npos);
  }
  {
    McpOptions o;
    o.project_dir = fs::temp_directory_path() / "kinex_definitely_missing_dir_9f3a";
    McpServer s(o);
    CHECK_FALSE(s.start(err));
  }
  {
    McpOptions o;
    o.project_dir = fs::temp_directory_path().root_path();  // a whole drive
    McpServer s(o);
    CHECK_FALSE(s.start(err));
  }
}

TEST_CASE("mcp_bad_json_keeps_running") {
  McpOptions o;
  o.max_line_bytes = 4096;
  Fixture f(o);

  // Parse error -> -32700 with null id.
  json r = send_raw(f.server, "{bad json");
  CHECK(r["error"]["code"] == -32700);
  CHECK(r["id"].is_null());
  // Invalid UTF-8.
  r = send_raw(f.server, std::string("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"\xff\xfe\"}"));
  CHECK(r["error"]["code"] == -32700);
  // Batches are not supported in 2025-06-18.
  r = send_raw(f.server, "[]");
  CHECK(r["error"]["code"] == -32600);
  r = send_raw(f.server, "42");
  CHECK(r["error"]["code"] == -32600);
  // Wrong jsonrpc version / missing method / bad id type.
  r = send(f.server, json{{"jsonrpc", "1.0"}, {"id", 1}, {"method", "ping"}});
  CHECK(r["error"]["code"] == -32600);
  r = send(f.server, json{{"jsonrpc", "2.0"}, {"id", 1}});
  CHECK(r["error"]["code"] == -32600);
  r = send(f.server, json{{"jsonrpc", "2.0"}, {"id", json::array()}, {"method", "ping"}});
  CHECK(r["error"]["code"] == -32600);
  // Deep nesting is refused before it can hurt.
  r = send_raw(f.server, std::string(3000, '['));
  CHECK(r.contains("error"));
  // Unknown method / unknown tool / bad arguments.
  r = send(f.server, req(5, "nope/nope"));
  CHECK(r["error"]["code"] == -32601);
  r = send(f.server, call_req(6, "no_such_tool"));
  CHECK(r["error"]["code"] == -32602);
  r = send(f.server, req(7, "tools/call", json{{"name", "describe"}, {"arguments", "x"}}));
  CHECK(r["error"]["code"] == -32602);
  r = send(f.server, req(8, "tools/call", json{{"arguments", json::object()}}));
  CHECK(r["error"]["code"] == -32602);
  // Responses from the client (no method) are ignored.
  CHECK(send(f.server, json{{"jsonrpc", "2.0"}, {"id", 3}, {"result", json::object()}}).is_null());

  // Whole stream: blank lines skipped, CRLF tolerated, oversized line rejected, the server keeps going.
  std::stringstream in, out;
  in << "\n" << req(1, "ping").dump() << "\r\n"
     << std::string(10000, 'x') << "\n"
     << "{oops\n"
     << req(2, "ping").dump() << "\n";
  CHECK(f.server.serve(in, out) == 0);
  std::vector<json> replies;
  std::string line;
  while (std::getline(out, line)) replies.push_back(json::parse(line));
  REQUIRE(replies.size() == 4);
  CHECK(replies[0]["id"] == 1);
  CHECK(replies[1]["error"]["code"] == -32600);
  CHECK(replies[1]["error"]["message"].get<std::string>().find("4096") != std::string::npos);
  CHECK(replies[2]["error"]["code"] == -32700);
  CHECK(replies[3]["id"] == 2);
  CHECK(replies[3]["result"] == json::object());
}

TEST_CASE("mcp_output_is_capped") {
  McpOptions o;
  o.max_text_bytes = 256;
  Fixture f(o);
  REQUIRE(!tool_error(send(f.server, call_req(1, "project_create", json{{"path", "."}}))));
  for (int i = 0; i < 20; ++i) send(f.server, call_req(2, "scene_create_entity", json{{"name", "Thing"}}));
  const json r = send(f.server, call_req(3, "journal_read", json{{"limit", 100}}));
  const std::string t = tool_text(r);
  CHECK(t.size() < 512);
  CHECK(t.find("truncated") != std::string::npos);
}

TEST_CASE("mcp_denies_commands_with_disallowed_effects") {
  TempDir d;
  McpOptions o;
  o.project_dir = d.path;
  McpServer s(o);
  CommandDesc run;
  run.name = "process.run";
  run.group = "process";
  run.doc = "Spawn a process (must never be reachable over MCP by default).";
  run.params_schema = json{{"type", "object"}};
  run.effects = {"process.run"};
  bool ran = false;
  run.run = [&ran](Context&, const json&) {
    ran = true;
    return Result::success();
  };
  REQUIRE(s.registry().add(run));
  std::string err;
  REQUIRE(s.start(err));
  const json tools = send(s, req(1, "tools/list"))["result"]["tools"];
  for (const json& t : tools) CHECK(t["name"] != "process_run");
  const json r = send(s, call_req(2, "process_run"));
  CHECK(r.contains("error"));
  CHECK_FALSE(ran);
}

TEST_CASE("screenshot_returns_png") {
  FakeRuntime rt;
  Fixture f({}, &rt);
  json r = send(f.server, call_req(1, "screenshot", json{{"width", 64}, {"height", 64}}));
  REQUIRE_FALSE(tool_error(r));
  const json& c = r["result"]["content"][0];
  CHECK(c["type"] == "image");
  CHECK(c["mimeType"] == "image/png");
  const std::string png = b64decode(c["data"].get<std::string>());
  REQUIRE(png.size() == sizeof(kTinyPng));
  CHECK(png.substr(1, 3) == "PNG");

  r = send(f.server, call_req(2, "playtest_step", json{{"steps", 3}}));
  CHECK_FALSE(tool_error(r));
  CHECK(rt.stepped == 3);
  r = send(f.server, call_req(3, "predict", json{{"steps", 10}}));
  CHECK_FALSE(tool_error(r));
  r = send(f.server, call_req(4, "playtest_step", json{{"steps", -1}}));
  CHECK(tool_error(r));
}

TEST_CASE("runtime_stub_reports_not_available") {
  Fixture f;  // no runtime -> stub
  for (const char* tool : {"screenshot", "playtest_step", "predict"}) {
    CAPTURE(tool);
    const json r = send(f.server, call_req(1, tool));
    CHECK(tool_error(r));
    CHECK(tool_text(r).find("not available in this build") != std::string::npos);
  }
}

TEST_CASE("resolve_inside_rejects_absolute_and_devices") {
  TempDir t;
  fs::path out;
  std::string err;
  for (const char* bad : {"C:\\x", "C:x", "/x", "\\x", "\\\\srv\\share", "NUL", "com1.txt", "a/LPT9", "a:b"}) {
    CAPTURE(bad);
    CHECK_FALSE(resolve_inside(t.path, bad, out, err));
  }
  // Portable rules, the same on every OS: no backslash, no ':', no trailing dot/space.
  for (const char* bad : {"a\\b", "..\\x", "a\\..\\..\\x", "sub/a:b", "a./b", "a /b", "...", ".. /x", "../x", "a/../../x"}) {
    CAPTURE(bad);
    CHECK_FALSE(resolve_inside(t.path, bad, out, err));
  }
  CHECK(resolve_inside(t.path, "console/null.txt", out, err));
  CHECK(resolve_inside(t.path, "a/../b", out, err));
  CHECK(resolve_inside(t.path, ".", out, err));
}

#ifdef _WIN32
TEST_CASE("mcp_end_to_end_over_pipes") {
  TempDir d;
  const std::wstring exe = fs::path(KINEX_EXE).wstring();
  std::wstring cmd = L"\"" + exe + L"\" --mcp \"" + d.path.wstring() + L"\"";

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
  REQUIRE(CreatePipe(&in_r, &in_w, &sa, 0));
  REQUIRE(CreatePipe(&out_r, &out_w, &sa, 0));
  REQUIRE(CreatePipe(&err_r, &err_w, &sa, 0));
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = err_w;
  PROCESS_INFORMATION pi{};
  REQUIRE(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
  CloseHandle(in_r);
  CloseHandle(out_w);
  CloseHandle(err_w);

  std::string input;
  input += req(1, "initialize", json{{"protocolVersion", "2025-06-18"}}).dump() + "\n";
  input += json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}.dump() + "\n";
  input += req(2, "tools/list").dump() + "\n";
  input += call_req(3, "project_create", json{{"path", "."}}).dump() + "\n";
  input += call_req(4, "scene_create_entity", json{{"name", "Pipe"}}).dump() + "\n";
  input += "{not json\n";
  input += call_req(5, "project_open", json{{"path", "..\\..\\Windows"}}).dump() + "\n";
  input += call_req(6, "describe").dump() + "\n";
  DWORD written = 0;
  REQUIRE(WriteFile(in_w, input.data(), static_cast<DWORD>(input.size()), &written, nullptr));
  CloseHandle(in_w);  // EOF -> server exits

  auto drain = [](HANDLE h) {
    std::string s;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) s.append(buf, n);
    return s;
  };
  // stderr is small here; read stdout fully first, then stderr.
  const std::string out = drain(out_r);
  const std::string errs = drain(err_r);
  REQUIRE(WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(out_r);
  CloseHandle(err_r);
  CAPTURE(errs);
  CHECK(code == 0);

  // stdout carries only JSON-RPC messages, one per line, LF-terminated.
  CHECK(out.find('\r') == std::string::npos);
  std::istringstream lines(out);
  std::string line;
  std::vector<json> replies;
  while (std::getline(lines, line)) {
    CAPTURE(line);
    json j;
    REQUIRE_NOTHROW(j = json::parse(line));
    CHECK(j["jsonrpc"] == "2.0");
    replies.push_back(j);
  }
  REQUIRE(replies.size() == 7);
  CHECK(replies[0]["result"]["protocolVersion"] == "2025-06-18");
  CHECK(replies[1]["result"]["tools"].size() > 10);
  CHECK_FALSE(replies[2]["result"]["isError"].get<bool>());
  CHECK_FALSE(replies[3]["result"]["isError"].get<bool>());
  CHECK(replies[4]["error"]["code"] == -32700);
  CHECK(replies[5]["result"]["isError"].get<bool>());
  CHECK(replies[6]["result"]["content"][0]["text"].get<std::string>().find("Pipe") != std::string::npos);
  CHECK(fs::exists(d.path / "kinex.project.json"));
}
#endif

// Screenshot region numbers are bounded (+-1e9): 1e300 would turn into inf in
// the float view and used to reach the grid loop.
TEST_CASE("mcp_screenshot_region_rejects_huge_numbers") {
  FakeRuntime rt;
  Fixture f({}, &rt);
  json r = send(f.server, call_req(1, "screenshot",
                                   json{{"region", {{"min", {-1e300, 0}}, {"max", {1e300, 1}}}}, {"grid", true}}));
  CHECK(tool_error(r));
  r = send(f.server, call_req(2, "screenshot", json{{"region", {{"min", {0, 0}}, {"max", {10, 10}}}}}));
  CHECK_FALSE(tool_error(r));
}

// ---- review fixes ------------------------------------------------------------------

namespace {

// Counts what the server asks of the runtime; can be told to fail or throw.
struct CountingRuntime : IMcpRuntime {
  int before = 0, ensured = 0;
  bool throw_in_before = false, fail_ensure = false, throw_in_ensure = false;
  void before_call(Context&) override {
    ++before;
    if (throw_in_before) throw std::runtime_error("boom in before_call");
  }
  Result ensure_simulation(Context&) override {
    ++ensured;
    if (throw_in_ensure) throw std::runtime_error("boom in attach");
    if (fail_ensure) return Result::failure("SimulationError", "cannot start the simulation: bad scene");
    return Result::success();
  }
  Result screenshot_png(Context&, const json&, std::vector<std::uint8_t>& png) override {
    png.assign(std::begin(kTinyPng), std::end(kTinyPng));
    return Result::success();
  }
  Result step(Context&, int n) override { return Result::success(json{{"text", "ok"}, {"steps", n}}); }
  Result predict(Context&, int n) override { return Result::success(json{{"text", "ok"}, {"steps", n}}); }
};

}  // namespace

// Reading and editing a project must not start the simulation (= must not run
// project scripts); only tools that act on the live world ask for it.
TEST_CASE("mcp_simulation_starts_only_for_tools_that_need_it") {
  CountingRuntime rt;
  Fixture f({}, &rt);
  REQUIRE_FALSE(tool_error(send(f.server, call_req(1, "project_create", json{{"path", "."}, {"name", "Lazy"}}))));
  int id = 10;
  for (const auto& [tool, args] : std::vector<std::pair<std::string, json>>{
           {"guide", json::object()},
           {"describe", json::object()},
           {"query", json::object()},
           {"scene_create_entity", json{{"name", "A"}}},
           {"scene_get", json{{"id", 1}}},
           {"journal_read", json::object()},
           {"undo", json::object()},
           {"redo", json::object()},
           {"logs_read", json::object()},
           {"screenshot", json::object()},
           {"project_save", json::object()},
           {"project_open", json{{"path", "."}}}}) {
    CAPTURE(tool);
    const json r = send(f.server, call_req(++id, tool, args));
    REQUIRE(r.contains("result"));
    CHECK(rt.ensured == 0);
  }
  CHECK(rt.before >= 12);  // the cheap hook still runs for every call
  // physics.* commands act on the live world: they ask for the simulation first.
  send(f.server, call_req(++id, "physics_info"));
  CHECK(rt.ensured == 1);
  send(f.server, call_req(++id, "physics_get_gravity"));
  CHECK(rt.ensured == 2);
  // The classification the server uses.
  for (const CommandDesc* d : f.server.registry().list()) {
    CAPTURE(d->name);
    CHECK(command_needs_simulation(*d) == (d->group == "physics" || d->group == "physics3d" || d->group == "cells" || d->group == "input" || d->group == "audio"));
  }
}

TEST_CASE("mcp_simulation_starts_for_grouped_physics_tool") {
  CountingRuntime rt;
  McpOptions o;
  o.group_threshold = 1;
  Fixture f(o, &rt);
  send(f.server, call_req(1, "scene", json{{"action", "create_entity"}, {"params", {{"name", "A"}}}}));
  CHECK(rt.ensured == 0);
  send(f.server, call_req(2, "physics", json{{"action", "info"}}));
  CHECK(rt.ensured == 1);
}

// A failure after the tool is known is a tool result (isError), never JSON-RPC -32603.
TEST_CASE("mcp_runtime_failures_are_tool_errors") {
  CountingRuntime rt;
  Fixture f({}, &rt);
  rt.throw_in_before = true;
  json r = send(f.server, call_req(1, "describe"));
  REQUIRE(r.contains("result"));
  CHECK_FALSE(r.contains("error"));
  CHECK(tool_error(r));
  CHECK(tool_text(r).find("boom in before_call") != std::string::npos);
  rt.throw_in_before = false;

  rt.fail_ensure = true;
  r = send(f.server, call_req(2, "physics_info"));
  REQUIRE(r.contains("result"));
  CHECK(tool_error(r));
  CHECK(tool_text(r).find("Error SimulationError: cannot start the simulation") != std::string::npos);
  rt.fail_ensure = false;

  rt.throw_in_ensure = true;
  r = send(f.server, call_req(3, "physics_info"));
  REQUIRE(r.contains("result"));
  CHECK(tool_error(r));
  CHECK(tool_text(r).find("boom in attach") != std::string::npos);
  rt.throw_in_ensure = false;

  // Still serving.
  CHECK_FALSE(tool_error(send(f.server, call_req(4, "describe"))));
}

TEST_CASE("mcp_notification_is_never_answered") {
  Fixture f;
  // No id + a method = notification: no reply, even with a wrong or missing "jsonrpc".
  CHECK(f.server.handle_message(R"({"jsonrpc":"1.0","method":"notifications/initialized"})").empty());
  CHECK(f.server.handle_message(R"({"method":"notifications/cancelled","params":{}})").empty());
  CHECK(f.server.handle_message(R"({"jsonrpc":2,"method":"tools/list"})").empty());
  CHECK(f.server.handle_message(R"({"jsonrpc":"2.0","method":"notifications/initialized"})").empty());
  // A request (with id) with a wrong version is still told so.
  const json r = send_raw(f.server, R"({"jsonrpc":"1.0","id":5,"method":"ping"})");
  CHECK(r["error"]["code"] == -32600);
  CHECK(r["id"] == 5);
}

TEST_CASE("mcp_old_protocol_gets_no_newer_fields") {
  FakeRuntime rt;
  {
    Fixture f({}, &rt);
    const json init = send(f.server, req(1, "initialize", json{{"protocolVersion", "2024-11-05"}}));
    CHECK(init["result"]["protocolVersion"] == "2024-11-05");
    CHECK_FALSE(init["result"]["serverInfo"].contains("title"));
    const json tools = send(f.server, req(2, "tools/list"));  // named: see schema_unknown_keywords_fail_loudly
    for (const json& t : tools["result"]["tools"]) {
      CAPTURE(t["name"]);
      CHECK_FALSE(t.contains("title"));
      CHECK_FALSE(t.contains("annotations"));
      CHECK(t.contains("inputSchema"));
    }
    const json r = send(f.server, call_req(3, "playtest_step", json{{"steps", 2}}));
    CHECK_FALSE(r["result"].contains("structuredContent"));
    CHECK(tool_text(r) == "stepped 2");
    const json p = send(f.server, call_req(4, "describe"));
    CHECK_FALSE(p["result"].contains("structuredContent"));
  }
  {
    CountingRuntime rt2;
    Fixture f({}, &rt2);
    send(f.server, req(1, "initialize", json{{"protocolVersion", "2025-03-26"}}));
    const json tools = send(f.server, req(2, "tools/list"));
    for (const json& t : tools["result"]["tools"]) {
      CHECK_FALSE(t.contains("title"));
      CHECK(t.contains("annotations"));  // annotations exist since 2025-03-26
    }
    CHECK_FALSE(send(f.server, call_req(3, "predict"))["result"].contains("structuredContent"));
  }
  {
    CountingRuntime rt2;  // its predict has a text and data
    Fixture f({}, &rt2);
    const json init = send(f.server, req(1, "initialize", json{{"protocolVersion", "2025-06-18"}}));
    CHECK(init["result"]["serverInfo"].contains("title"));
    const json tools = send(f.server, req(2, "tools/list"));
    for (const json& t : tools["result"]["tools"]) CHECK(t.contains("title"));
    CHECK(send(f.server, call_req(3, "predict"))["result"].contains("structuredContent"));
  }
}

// The guides name tools as group_action; a grouped session is told how to read that.
TEST_CASE("mcp_grouped_mode_is_explained") {
  McpOptions o;
  o.group_threshold = 1;
  Fixture grouped(o);
  const std::string ins = send(grouped.server, req(1, "initialize"))["result"]["instructions"].get<std::string>();
  CHECK(ins.find("\"action\": \"create_entity\"") != std::string::npos);
  CHECK(tool_text(send(grouped.server, call_req(2, "guide"))).find("one tool per group") != std::string::npos);
  REQUIRE(grouped.server.tools().find("scene") != nullptr);
  CHECK(grouped.server.tools().find("scene_create_entity") == nullptr);

  Fixture flat;
  REQUIRE(flat.server.tools().find("scene_create_entity") != nullptr);
  // Every topic that names a per-command tool also says what to do in grouped mode.
  for (const char* topic : {"basics", "playtest", "world-building", "mcp", "commands"}) {
    CAPTURE(topic);
    const std::string text = tool_text(send(flat.server, call_req(3, "guide", json{{"topic", topic}})));
    CHECK(text.find("action") != std::string::npos);
    CHECK(text.find("group") != std::string::npos);
  }
}

// One log line is capped, so script output cannot grow the process through the log ring.
TEST_CASE("log_line_is_capped") {
  Log::set_sink([](LogLevel, std::string_view) {});
  Log::clear_recent();
  std::size_t sink_size = 0;
  Log::set_sink([&](LogLevel, std::string_view m) { sink_size = m.size(); });
  Log::write(LogLevel::Info, std::string(1 << 20, 'x'));
  Log::write(LogLevel::Info, std::string(100000, '\n'));  // every byte would escape to two
  std::string utf;
  for (int i = 0; i < 4000; ++i) utf += "\xD0\xB6";  // 8000 bytes of 2-byte characters
  Log::write(LogLevel::Info, utf);
  Log::write(LogLevel::Info, "short");
  Log::set_sink(nullptr);
  const auto lines = Log::recent(10);
  REQUIRE(lines.size() == 4);
  for (int i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(lines[i].size() <= Log::kMaxLineBytes + 64);
    CHECK(lines[i].find("...[truncated, ") != std::string::npos);
  }
  CHECK(lines[0].find("1048576 bytes]") != std::string::npos);
  // Cut on a character boundary: the kept part is whole 2-byte characters.
  const std::string kept = lines[2].substr(std::string("[info] ").size(), lines[2].find(" ...[") - 7);
  CHECK(kept.size() % 2 == 0);
  CHECK(lines[3] == "[info] short");
  CHECK(sink_size == 5);
  Log::clear_recent();
}
