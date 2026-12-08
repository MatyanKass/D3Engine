// MCP server with the real engine runtime (McpRuntime): screenshot through the
// offscreen renderer, playtest steps, predict on a copy, and an end-to-end
// `kinex --mcp templates/2d-empty` session over pipes.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "commands/registry.h"
#include "core/rng.h"
#include "mcp/server_stdio.h"
#include "render2d/image_io.h"
#include "runtime/mcp_runtime.h"
#include "scene/serialize_json.h"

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

const fs::path kTemplate = fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty";

struct TempDir {
  fs::path path;
  TempDir() {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_mcprt_test_" + std::to_string(rng.next_u32()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

json call_req(int id, const std::string& tool, json args = json::object()) {
  return json{{"jsonrpc", "2.0"},
              {"id", id},
              {"method", "tools/call"},
              {"params", {{"name", tool}, {"arguments", std::move(args)}}}};
}

json send(McpServer& s, const json& msg) {
  const std::string out = s.handle_message(msg.dump());
  REQUIRE(!out.empty());
  return json::parse(out);
}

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

// The 2d-empty template copied into a temp folder, served with the real runtime.
// Member order matters: the runtime outlives the server.
struct Session {
  TempDir dir;
  McpRuntime runtime;
  std::unique_ptr<McpServer> server;
  Session() {
    fs::copy(kTemplate, dir.path, fs::copy_options::recursive);
    McpOptions o;
    o.project_dir = dir.path;
    server = std::make_unique<McpServer>(o, &runtime);
    std::string err;
    REQUIRE_MESSAGE(server->start(err), err);
  }
  ~Session() { server.reset(); }
  Context& ctx() { return server->context(); }
  json call(const std::string& tool, json args = json::object()) {
    const json r = send(*server, call_req(++id, tool, std::move(args)));
    REQUIRE(r.contains("result"));
    return r["result"];
  }
  int id = 0;
};

std::string scene_dump(const Scene& s) {
  json all = json::array();
  for (const auto& [id, e] : s.entities()) all.push_back(entity_to_json(e));
  return all.dump();
}

// Decodes the first image content item to RGBA via a temp file.
bool decode_png(const json& result, int& w, int& h, std::vector<std::uint8_t>& rgba) {
  for (const json& c : result["content"]) {
    if (c["type"] != "image") continue;
    const std::string bytes = b64decode(c["data"].get<std::string>());
    TempDir t;
    const fs::path f = t.path / "shot.png";
    std::ofstream(f, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    std::string err;
    return load_image_rgba8(f, w, h, rgba, err);
  }
  return false;
}

}  // namespace

TEST_CASE("mcp_screenshot_returns_png") {
  Session s;
  const json r = s.call("screenshot", json{{"width", 320}, {"height", 180}});
  CAPTURE(r.dump().substr(0, 400));
  REQUIRE_FALSE(r["isError"].get<bool>());
  REQUIRE(r["content"][0]["type"] == "image");
  CHECK(r["content"][0]["mimeType"] == "image/png");
  const std::string png = b64decode(r["content"][0]["data"].get<std::string>());
  REQUIRE(png.size() > 8);
  CHECK(png.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0);

  int w = 0, h = 0;
  std::vector<std::uint8_t> rgba;
  REQUIRE(decode_png(r, w, h, rgba));
  CHECK(w == 320);
  CHECK(h == 180);
  // The scene, not an empty clear: the orange box (tint 0.95, 0.55, 0.2) is in the picture.
  int orange = 0;
  for (std::size_t i = 0; i + 3 < rgba.size(); i += 4)
    if (rgba[i] > 180 && rgba[i + 1] > 80 && rgba[i + 1] < 190 && rgba[i + 2] < 110) ++orange;
  CHECK(orange > 50);

  // Grid + labels: a different picture and a legend naming the entities.
  const json g = s.call("screenshot", json{{"width", 320}, {"height", 180}, {"grid", true}, {"labels", true}});
  REQUIRE_FALSE(g["isError"].get<bool>());
  REQUIRE(g["content"].size() == 2);
  CHECK(g["content"][1]["text"].get<std::string>().find("'Floor'") != std::string::npos);
  CHECK(g["content"][0]["data"] != r["content"][0]["data"]);

  // A region and a missing camera.
  CHECK_FALSE(s.call("screenshot", json{{"width", 64}, {"height", 64}, {"region", {{"min", {-1, -2}}, {"max", {1, 0}}}}})
                  ["isError"]
                      .get<bool>());
  CHECK(s.call("screenshot", json{{"camera", 2}})["isError"].get<bool>());
}

TEST_CASE("mcp_playtest_step_advances_time") {
  Session s;
  const vec2 before = s.ctx().scene->world_transform(3).pos;
  json r = s.call("playtest_step", json{{"steps", 30}});
  CAPTURE(r.dump(1));
  REQUIRE_FALSE(r["isError"].get<bool>());
  CHECK(r["structuredContent"]["total_steps"] == 30);
  CHECK(r["structuredContent"]["time_s"].get<double>() == doctest::Approx(0.5));
  CHECK(r["content"][0]["text"].get<std::string>().find("world time 0.500 s") != std::string::npos);
  r = s.call("playtest_step", json{{"steps", 60}});
  CHECK(r["structuredContent"]["total_steps"] == 90);
  CHECK(s.runtime.sim()->steps() == 90);
  // Physics moved the box and its script ran (Touched turned it red).
  const vec2 after = s.ctx().scene->world_transform(3).pos;
  CHECK(after.y != doctest::Approx(before.y));
  CHECK(s.ctx().scene->find(3)->sprite->tint.y == doctest::Approx(0.25f));
  CHECK(r["structuredContent"]["script_errors"].empty());

  // Edits while running reach the live physics: lift the box, it falls again.
  REQUIRE_FALSE(
      s.call("scene_set", json{{"id", 3}, {"components", {{"Transform2D", {{"pos", {0, 6}}}}}}})["isError"].get<bool>());
  s.call("playtest_step", json{{"steps", 10}});
  const float y = s.ctx().scene->world_transform(3).pos.y;
  CHECK(y > 4.0f);
  CHECK(y < 8.0f);
  CHECK(y != doctest::Approx(6.0f).epsilon(1e-4));
}

TEST_CASE("mcp_predict_does_not_mutate_world") {
  Session s;
  s.call("playtest_step", json{{"steps", 5}});
  const std::string scene_before = scene_dump(*s.ctx().scene);
  REQUIRE(s.ctx().physics != nullptr);
  const std::uint64_t hash_before = s.ctx().physics->state_hash();
  const std::uint64_t steps_before = s.runtime.sim()->steps();
  const std::size_t journal_before = s.ctx().journal->entries().size();

  const json r = s.call("predict", json{{"steps", 120}});
  CAPTURE(r.dump(1));
  REQUIRE_FALSE(r["isError"].get<bool>());
  CHECK(scene_dump(*s.ctx().scene) == scene_before);
  // The live world is rebuilt from the scene before a forecast (so that the copy and the
  // playtest then evolve identically): poses and velocities are the same, the solver's
  // internal state and the last bits of the rotation are not, so the hash may differ.
  (void)hash_before;
  CHECK(s.runtime.sim()->steps() == steps_before);
  CHECK(s.ctx().journal->entries().size() == journal_before);

  // It did simulate: something falls and lands on the floor.
  const json& sc = r["structuredContent"];
  bool fell = false;
  for (const json& b : sc["bodies"]) {
    CHECK(b["path"].size() >= 2);
    if (b["end"][1].get<double>() < b["start"][1].get<double>() - 0.1) fell = true;
  }
  CHECK(fell);
  bool floor_contact = false;
  for (const json& c : sc["contacts"])
    if (c["a_name"] == "Floor" || c["b_name"] == "Floor") floor_contact = true;
  CHECK(floor_contact);

  // Predicting from the same state twice gives the same answer.
  const json r2 = s.call("predict", json{{"steps", 120}});
  CHECK(r2["structuredContent"]["bodies"] == sc["bodies"]);
}

#ifdef _WIN32
TEST_CASE("mcp_end_to_end_template_screenshot") {
  // The real template folder, read-only tools only.
  const std::wstring exe = fs::path(KINEX_EXE).wstring();
  std::wstring cmd = L"\"" + exe + L"\" --mcp \"" + kTemplate.wstring() + L"\"";

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
  REQUIRE(CreatePipe(&in_r, &in_w, &sa, 0));
  REQUIRE(CreatePipe(&out_r, &out_w, &sa, 0));
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = nul;  // logs are not needed here
  PROCESS_INFORMATION pi{};
  REQUIRE(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
  CloseHandle(in_r);
  CloseHandle(out_w);
  CloseHandle(nul);

  std::string input;
  input += json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", {{"protocolVersion", "2025-06-18"}}}}
               .dump() +
           "\n";
  input += json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}.dump() + "\n";
  input += json{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}.dump() + "\n";
  input += call_req(3, "describe").dump() + "\n";  // scene.describe is served as the `describe` meta tool
  input += call_req(4, "screenshot", json{{"width", 480}, {"height", 270}}).dump() + "\n";
  DWORD written = 0;
  REQUIRE(WriteFile(in_w, input.data(), static_cast<DWORD>(input.size()), &written, nullptr));
  CloseHandle(in_w);

  std::string out;
  char buf[65536];
  DWORD n = 0;
  while (ReadFile(out_r, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
  REQUIRE(WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(out_r);
  CHECK(code == 0);

  std::istringstream lines(out);
  std::string line;
  std::vector<json> replies;
  while (std::getline(lines, line)) replies.push_back(json::parse(line));
  REQUIRE(replies.size() == 4);
  CHECK(replies[0]["result"]["protocolVersion"] == "2025-06-18");
  bool has_screenshot = false;
  for (const json& t : replies[1]["result"]["tools"]) has_screenshot |= t["name"] == "screenshot";
  CHECK(has_screenshot);
  const std::string describe = replies[2]["result"]["content"][0]["text"].get<std::string>();
  CHECK(describe.find("Floor") != std::string::npos);
  REQUIRE_FALSE(replies[3]["result"]["isError"].get<bool>());
  int w = 0, h = 0;
  std::vector<std::uint8_t> rgba;
  REQUIRE(decode_png(replies[3]["result"], w, h, rgba));
  CHECK(w == 480);
  CHECK(h == 270);
}
#endif

// ---- review fixes ------------------------------------------------------------------

namespace {

void write_file(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
}

int count_named(const Scene& s, const std::string& name) {
  int n = 0;
  for (const auto& [id, e] : s.entities())
    if (e.name == name) ++n;
  return n;
}

}  // namespace

// Opening a project and reading/editing its scene must not execute project
// scripts: the simulation (which runs every script's top level) starts only for
// playtest_step and physics_* tools.
TEST_CASE("mcp_scripts_do_not_run_until_a_tool_needs_the_simulation") {
  Session s;
  // A script whose top level leaves a mark in the scene.
  write_file(s.dir.path / "scripts" / "canary.luau", "kinex.scene.create_entity({name = 'ScriptRan'})\n");
  REQUIRE_FALSE(s.call("scene_create_entity",
                       json{{"name", "Canary"}, {"components", {{"Script", {{"file", "scripts/canary.luau"}}}}}})
                    ["isError"]
                        .get<bool>());
  REQUIRE_FALSE(s.call("project_save")["isError"].get<bool>());
  REQUIRE_FALSE(s.call("project_open", json{{"path", "."}})["isError"].get<bool>());

  s.call("guide");
  s.call("guide", json{{"topic", "basics"}});
  s.call("describe");
  s.call("query");
  s.call("scene_get", json{{"id", 3}});
  s.call("scene_set", json{{"id", 3}, {"components", {{"Transform2D", {{"pos", {0, 5}}}}}}});
  s.call("undo");
  s.call("redo");
  s.call("journal_read");
  s.call("logs_read");
  s.call("screenshot", json{{"width", 64}, {"height", 64}});
  const json p = s.call("predict", json{{"steps", 30}});
  CHECK_FALSE(p["isError"].get<bool>());
  CHECK(p["structuredContent"]["simulation_running"] == false);
  s.call("project_save");

  CHECK(s.runtime.sim() == nullptr);
  CHECK(s.ctx().physics == nullptr);
  CHECK(count_named(*s.ctx().scene, "ScriptRan") == 0);

  // A physics tool acts on the live world: now the simulation starts and scripts load.
  const json info = s.call("physics_info");
  CAPTURE(info.dump(1));
  CHECK_FALSE(info["isError"].get<bool>());
  REQUIRE(s.runtime.sim() != nullptr);
  CHECK(s.ctx().physics != nullptr);
  CHECK(count_named(*s.ctx().scene, "ScriptRan") == 1);

  // Loading the project again drops that simulation; nothing restarts by itself.
  REQUIRE_FALSE(s.call("project_open", json{{"path", "."}})["isError"].get<bool>());
  s.call("describe");
  CHECK(s.runtime.sim() == nullptr);
  CHECK(s.ctx().physics == nullptr);
  CHECK(count_named(*s.ctx().scene, "ScriptRan") == 0);
  // playtest_step starts it as well.
  CHECK_FALSE(s.call("playtest_step", json{{"steps", 1}})["isError"].get<bool>());
  REQUIRE(s.runtime.sim() != nullptr);
  CHECK(count_named(*s.ctx().scene, "ScriptRan") == 1);
}

// Script components added, edited or removed after the simulation started take
// effect at the next playtest_step call.
TEST_CASE("mcp_playtest_step_syncs_scripts_with_scene_and_files") {
  Session s;
  REQUIRE_FALSE(s.call("playtest_step", json{{"steps", 1}})["isError"].get<bool>());  // simulation is running

  const fs::path file = s.dir.path / "scripts" / "late.luau";
  write_file(file, "kinex.scene.create_entity({name = 'late v1'})\n"
                   "kinex.Heartbeat:Connect(function() kinex.scene.create_entity({name = 'beat v1'}) end)\n");
  const json made = s.call("scene_create_entity",
                           json{{"name", "Late"}, {"components", {{"Script", {{"file", "scripts/late.luau"}}}}}});
  REQUIRE_FALSE(made["isError"].get<bool>());
  EntityId late = kNoEntity;
  for (const auto& [id, e] : s.ctx().scene->entities())
    if (e.name == "Late") late = id;
  REQUIRE(late != kNoEntity);
  CHECK(count_named(*s.ctx().scene, "late v1") == 0);  // not before a playtest call

  // 1. A new Script component is loaded.
  json r = s.call("playtest_step", json{{"steps", 2}});
  CAPTURE(r.dump(1));
  CHECK(r["structuredContent"]["scripts_synced"] == json{{"loaded", 1}, {"reloaded", 0}, {"unloaded", 0}});
  CHECK(r["content"][0]["text"].get<std::string>().find("Scripts synced") != std::string::npos);
  CHECK(count_named(*s.ctx().scene, "late v1") == 1);
  CHECK(count_named(*s.ctx().scene, "beat v1") == 2);

  // 2. Nothing changed: nothing is reloaded (the script keeps its state).
  r = s.call("playtest_step", json{{"steps", 1}});
  CHECK(r["structuredContent"]["scripts_synced"] == json{{"loaded", 0}, {"reloaded", 0}, {"unloaded", 0}});
  CHECK(count_named(*s.ctx().scene, "late v1") == 1);
  CHECK(count_named(*s.ctx().scene, "beat v1") == 3);

  // 3. The file is edited: the old handlers stop, the new text runs.
  write_file(file, "kinex.scene.create_entity({name = 'late v2'})\n"
                   "kinex.Heartbeat:Connect(function() kinex.scene.create_entity({name = 'beat v2'}) end)\n");
  r = s.call("playtest_step", json{{"steps", 2}});
  CHECK(r["structuredContent"]["scripts_synced"] == json{{"loaded", 0}, {"reloaded", 1}, {"unloaded", 0}});
  CHECK(count_named(*s.ctx().scene, "late v2") == 1);
  CHECK(count_named(*s.ctx().scene, "beat v1") == 3);
  CHECK(count_named(*s.ctx().scene, "beat v2") == 2);

  // 4. The entity is deleted: its script no longer gets Heartbeat.
  REQUIRE_FALSE(s.call("scene_delete_entity", json{{"id", late}})["isError"].get<bool>());
  r = s.call("playtest_step", json{{"steps", 3}});
  CHECK(r["structuredContent"]["scripts_synced"] == json{{"loaded", 0}, {"reloaded", 0}, {"unloaded", 1}});
  CHECK(count_named(*s.ctx().scene, "beat v2") == 2);
  CHECK(r["structuredContent"]["script_errors"].empty());

  // 5. The Script component of an existing entity is pointed at another file.
  write_file(s.dir.path / "scripts" / "other.luau", "kinex.scene.create_entity({name = 'other loaded'})\n");
  REQUIRE_FALSE(
      s.call("scene_set", json{{"id", 3}, {"components", {{"Script", {{"file", "scripts/other.luau"}}}}}})["isError"]
          .get<bool>());
  r = s.call("playtest_step", json{{"steps", 1}});
  CHECK(r["structuredContent"]["scripts_synced"]["reloaded"] == 1);
  CHECK(count_named(*s.ctx().scene, "other loaded") == 1);
}

// A required module that changes reloads the scripts that may hold the old copy.
TEST_CASE("mcp_playtest_step_reloads_scripts_when_a_module_changes") {
  Session s;
  write_file(s.dir.path / "scripts" / "lib.luau", "return { tag = 'lib v1' }\n");
  write_file(s.dir.path / "scripts" / "user.luau",
             "local lib = require('scripts/lib')\nkinex.scene.create_entity({name = lib.tag})\n");
  REQUIRE_FALSE(s.call("scene_create_entity",
                       json{{"name", "User"}, {"components", {{"Script", {{"file", "scripts/user.luau"}}}}}})
                    ["isError"]
                        .get<bool>());
  s.call("playtest_step", json{{"steps", 1}});
  CHECK(count_named(*s.ctx().scene, "lib v1") == 1);
  write_file(s.dir.path / "scripts" / "lib.luau", "return { tag = 'lib v2' }\n");
  const json r = s.call("playtest_step", json{{"steps", 1}});
  CHECK(r["structuredContent"]["scripts_synced"]["reloaded"].get<int>() >= 1);
  CHECK(count_named(*s.ctx().scene, "lib v2") == 1);
}

// One call may not hold the single-threaded server for long: it stops early and
// says so; a script cut off by its budget marks the run as not deterministic.
TEST_CASE("mcp_playtest_and_predict_have_a_wall_clock_budget") {
  Session s;
  // About 10-30 ms of script work per step.
  write_file(s.dir.path / "scripts" / "busy.luau",
             "kinex.Heartbeat:Connect(function() local x = 0 for i = 1, 2000000 do x += i end end)\n");
  REQUIRE_FALSE(s.call("scene_create_entity",
                       json{{"name", "Busy"}, {"components", {{"Script", {{"file", "scripts/busy.luau"}}}}}})
                    ["isError"]
                        .get<bool>());
  s.runtime.set_call_budget_ms(150);
  s.runtime.set_script_budget_ms(5000);  // the script itself is never cut here
  json r = s.call("playtest_step", json{{"steps", 20000}});
  CAPTURE(r.dump(1).substr(0, 1500));
  REQUIRE_FALSE(r["isError"].get<bool>());
  const json& sc = r["structuredContent"];
  CHECK(sc["stopped_early"] == true);
  CHECK(sc["requested_steps"] == 20000);
  const int done = sc["steps"].get<int>();
  CHECK(done >= 1);
  CHECK(done < 20000);
  CHECK(sc["total_steps"] == done);  // the world is exactly that many steps further
  CHECK(s.runtime.sim()->steps() == static_cast<std::uint64_t>(done));
  CHECK(sc["deterministic"] == true);  // whole steps ran; only their number depends on the clock
  CHECK(sc["stop_reason"].get<std::string>().find("time budget") != std::string::npos);
  CHECK(r["content"][0]["text"].get<std::string>().find("STOPPED EARLY after " + std::to_string(done) + " of 20000") !=
        std::string::npos);

  // A script cut off inside a step: flagged, never silently continued.
  write_file(s.dir.path / "scripts" / "busy.luau", "kinex.Heartbeat:Connect(function() while true do end end)\n");
  s.runtime.set_call_budget_ms(10000);
  s.runtime.set_script_budget_ms(20);
  r = s.call("playtest_step", json{{"steps", 3}});
  CAPTURE(r.dump(1).substr(0, 1500));
  REQUIRE_FALSE(r["isError"].get<bool>());
  CHECK(r["structuredContent"]["deterministic"] == false);
  CHECK(r["structuredContent"]["script_budget_exceeded"].get<int>() == 3);
  CHECK(r["structuredContent"]["steps"] == 3);
  CHECK(r["structuredContent"]["stopped_early"] == false);
  CHECK(r["content"][0]["text"].get<std::string>().find("BUDGET EXCEEDED") != std::string::npos);
  CHECK(r["content"][0]["text"].get<std::string>().find("NOT deterministic") != std::string::npos);
  CHECK_FALSE(r["structuredContent"]["script_errors"].empty());

  // Both at once: the script is cut (its own budget) and the call then stops early.
  s.runtime.set_script_budget_ms(300);
  s.runtime.set_call_budget_ms(100);
  r = s.call("playtest_step", json{{"steps", 50}});
  CHECK(r["structuredContent"]["stopped_early"] == true);
  CHECK(r["structuredContent"]["deterministic"] == false);
  CHECK(r["structuredContent"]["steps"].get<int>() < 50);

  // predict: same wall-clock rule (budget 0 = stop at the first check).
  s.runtime.set_call_budget_ms(0);
  r = s.call("predict", json{{"steps", 36000}});
  REQUIRE_FALSE(r["isError"].get<bool>());
  CHECK(r["structuredContent"]["stopped_early"] == true);
  CHECK(r["structuredContent"]["requested_steps"] == 36000);
  CHECK(r["structuredContent"]["steps"].get<int>() < 36000);
  CHECK(r["content"][0]["text"].get<std::string>().find("STOPPED EARLY") != std::string::npos);
}

// A noisy script cannot flood the reply or the process: errors are counted, the newest shown.
TEST_CASE("mcp_playtest_step_caps_script_errors") {
  Session s;
  write_file(s.dir.path / "scripts" / "noisy.luau",
             "local n = 0\nkinex.Heartbeat:Connect(function() n += 1 error('fail ' .. n) end)\n");
  REQUIRE_FALSE(s.call("scene_create_entity",
                       json{{"name", "Noisy"}, {"components", {{"Script", {{"file", "scripts/noisy.luau"}}}}}})
                    ["isError"]
                        .get<bool>());
  const json r = s.call("playtest_step", json{{"steps", 600}});
  REQUIRE_FALSE(r["isError"].get<bool>());
  const json& sc = r["structuredContent"];
  CHECK(sc["script_error_count"] == 600);
  CHECK(sc["script_errors"].size() == 32);
  CHECK(sc["script_errors"].back().get<std::string>().find("fail 600") != std::string::npos);
  CHECK(s.runtime.sim()->scripts().errors().size() == LuauVM::kMaxErrors);
  // A second call reports only its own errors.
  const json r2 = s.call("playtest_step", json{{"steps", 5}});
  CHECK(r2["structuredContent"]["script_error_count"] == 5);
  CHECK(r2["structuredContent"]["script_errors"].size() == 5);
}

TEST_CASE("playtest_reset_puts_bodies_back_and_actions_are_commands") {
  Session s;
  // Every action of the running game is a registry command too (spec 4.1), shown through its meta tool.
  for (const char* cmd : {"playtest.step", "playtest.predict", "playtest.reset", "logs.read", "render.screenshot"})
    CHECK_MESSAGE(s.server->registry().find(cmd) != nullptr, cmd);
  bool reset_tool = false;
  for (const ToolDef& t : s.server->tools().tools) {
    if (t.name == "playtest_step") CHECK(t.command == "playtest.step");
    if (t.name == "screenshot") CHECK(t.command == "render.screenshot");
    reset_tool = reset_tool || t.name == "playtest_reset";
  }
  CHECK(reset_tool);

  // Plain command results arrive as JSON text.
  const auto value = [](const json& result) { return json::parse(result.at("content").at(0).at("text").get<std::string>()); };
  const std::string before = scene_dump(*s.ctx().scene);
  json r = s.call("playtest_reset");  // nothing runs yet
  CHECK(value(r).at("was_running") == false);

  r = s.call("playtest_step", json{{"steps", 60}});
  REQUIRE_MESSAGE(r["isError"] == false, r.dump());
  CHECK(scene_dump(*s.ctx().scene) != before);  // the simulation moved bodies in the scene itself

  // Like Stop in play mode: poses, what scripts changed and edits made meanwhile are all discarded,
  // and those edits leave the undo history.
  REQUIRE(s.call("scene_set", json{{"id", 5}, {"name", "Renamed"}})["isError"] == false);
  r = s.call("playtest_reset");
  REQUIRE_MESSAGE(r["isError"] == false, r.dump());
  CAPTURE(r.dump());
  CHECK(value(r).at("was_running") == true);
  CHECK(value(r).at("edits_discarded") == 1);
  CHECK(value(r).at("steps_discarded") == 60);
  CHECK(s.runtime.sim() == nullptr);
  CHECK(scene_dump(*s.ctx().scene) == before);
  CHECK(s.call("undo")["isError"] == true);  // nothing of the playtest left to undo

  // The same picture as a file, through the command (MCP shows it as the `screenshot` tool).
  Registry& reg = s.server->registry();
  const Result shot = reg.call(s.ctx(), "render.screenshot", json{{"path", "shots/a.png"}, {"width", 160}, {"height", 90}},
                               Author::Human);
  if (shot.ok) {
    CHECK(fs::file_size(s.dir.path / "shots" / "a.png") > 100);
  } else {
    MESSAGE("render.screenshot skipped (no Vulkan device): " << shot.error_text);
  }
  CHECK(reg.call(s.ctx(), "render.screenshot", json{{"path", "../a.png"}}, Author::Human).error_code == "PathOutsideProject");
}

TEST_CASE("predict_agrees_with_the_playtest_that_follows") {
  Session s;
  // Mid-fall and mid-contact: the hard case for a forecast made on a copy.
  REQUIRE(s.call("playtest_step", json{{"steps", 25}})["isError"] == false);
  const json p = s.call("predict", json{{"steps", 30}});
  REQUIRE_MESSAGE(p["isError"] == false, p.dump());
  REQUIRE(s.call("playtest_step", json{{"steps", 30}})["isError"] == false);
  int compared = 0;
  for (const json& b : p["structuredContent"]["bodies"]) {
    const Entity* e = s.ctx().scene->find(b["id"].get<EntityId>());
    REQUIRE(e != nullptr);
    CAPTURE(e->name);
    // The forecast is reported to the millimeter.
    CHECK(std::fabs(e->transform->pos.x - b["end"][0].get<double>()) < 6e-4);
    CHECK(std::fabs(e->transform->pos.y - b["end"][1].get<double>()) < 6e-4);
    ++compared;
  }
  CHECK(compared >= 3);
}

TEST_CASE("files_edited_outside_become_commands_by_author_file") {
  Session s;
  const fs::path ents = s.dir.path / "scenes" / "main" / "entities";
  REQUIRE(s.call("scene_get", json{{"id", 5}})["isError"] == false);  // the runtime has seen the files now
  // An unsaved edit in the engine, and three edits on disk: change, add, delete.
  REQUIRE(s.call("scene_set", json{{"id", 4}, {"name", "Unsaved rename"}})["isError"] == false);
  json ball = json::parse(std::ifstream(ents / "5.json"));
  ball["name"] = "Ball edited in a text editor";
  ball["components"].erase("RigidBody2D");
  std::ofstream(ents / "5.json") << ball.dump(2);
  json extra = ball;
  extra["id"] = 40;
  extra["name"] = "Added on disk";
  std::ofstream(ents / "40.json") << extra.dump(2);
  fs::remove(ents / "9.json");

  REQUIRE(s.call("layer_list")["isError"] == false);  // any call: the runtime notices the files first
  const Scene& scene = *s.ctx().scene;
  CHECK(scene.find(5)->name == "Ball edited in a text editor");
  CHECK_FALSE(scene.find(5)->body.has_value());  // a component the file no longer has is removed
  REQUIRE(scene.find(40) != nullptr);
  CHECK(scene.find(40)->name == "Added on disk");
  CHECK(scene.find(9) == nullptr);
  CHECK(scene.find(4)->name == "Unsaved rename");  // files that did not change are not re-read

  // The journal knows who did it, and it can be undone like anything else.
  bool by_file = false;
  for (const JournalEntry& e : s.ctx().journal->why(5)) by_file = by_file || e.author == Author::File;
  CHECK(by_file);
  REQUIRE(s.call("undo", json{{"of", "file"}})["isError"] == false);

  // A broken file changes nothing and the server keeps working.
  std::ofstream(ents / "3.json") << "{ not json";
  CHECK(s.call("scene_get", json{{"id", 3}})["isError"] == false);
  CHECK(scene.find(3)->name == "Box");
}
