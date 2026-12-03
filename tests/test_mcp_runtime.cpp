// MCP server with the real engine runtime (McpRuntime): screenshot through the
// offscreen renderer, playtest steps, predict on a copy, and an end-to-end
// `kinex --mcp templates/2d-empty` session over pipes.
#include <doctest/doctest.h>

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
  CHECK(s.ctx().physics->state_hash() == hash_before);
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
