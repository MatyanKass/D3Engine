// Kinex (D3 Engine) — MCP server over stdio (JSON-RPC 2.0, one JSON message per
// line, protocol 2025-06-18; older client versions accepted). Methods:
// initialize, notifications/initialized, ping, tools/list, tools/call.
//
// Security model (spec 4.7, 4.11; details in docs/mcp.md):
//  * the session is confined to one project folder (Context::fs_root); no folder
//    = refuse to start; a drive root is refused too;
//  * every path goes through resolve_inside: "..", absolute, drive letters, UNC,
//    backslashes, device names, ':' streams and symlinks leading out are rejected
//    (the same rules on every OS);
//  * project scripts run only once a tool needs the live simulation
//    (playtest_step, physics.*), never for opening, reading or editing a project;
//  * only commands whose effects are in `allowed_effects` are exposed
//    (default: scene.write, fs.read, fs.write, journal.write, physics.write, project.write —
//    no process.run, no net);
//  * input lines are capped (default 8 MB) and JSON nesting is capped; tool
//    text output and images are capped;
//  * the server never spawns processes; stdout carries only protocol messages.
#pragma once

#include <cstddef>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/journal.h"
#include "commands/registry.h"
#include "mcp/guide.h"
#include "mcp/runtime.h"
#include "mcp/tools_from_registry.h"
#include "scene/project.h"
#include "scene/scene.h"

namespace d3::mcp {

inline constexpr const char* kLatestProtocol = "2025-06-18";

struct McpOptions {
  std::filesystem::path project_dir;              // required
  std::size_t max_line_bytes = 8u << 20;          // one incoming message
  std::size_t max_text_bytes = 1u << 20;          // text content of one tool result
  std::size_t max_image_bytes = 16u << 20;        // PNG of one screenshot
  std::size_t max_json_depth = 64;                // nesting of one incoming message
  std::size_t group_threshold = kDefaultGroupThreshold;
  std::set<std::string> allowed_effects{"scene.write", "fs.read", "fs.write", "journal.write", "physics.write",
                                        "project.write", "sim.control", "input.write", "input.inject", "audio.write"};
};

class McpServer {
 public:
  // runtime == nullptr: screenshot/playtest_step/predict answer "not available in this build".
  explicit McpServer(McpOptions options, IMcpRuntime* runtime = nullptr);

  // Built-in commands are registered by the constructor; add more before start().
  Registry& registry() { return registry_; }
  Context& context() { return ctx_; }
  const ToolTable& tools() const { return tools_; }

  // Validates the project folder, confines the session to it, opens the project
  // if it has kinex.project.json, builds the tool table. False + error = refuse to serve.
  bool start(std::string& error);

  // Handles one framed message (without the trailing newline). Returns the reply
  // line without newline, or "" when nothing must be sent (notification, response).
  std::string handle_message(std::string_view line);

  // Reads newline-delimited messages from `in` until EOF, writes replies to `out`
  // (each followed by '\n', flushed). Returns 0.
  int serve(std::istream& in, std::ostream& out);

 private:
  nlohmann::json dispatch(const std::string& method, const nlohmann::json& params, bool& has_error,
                          int& err_code, std::string& err_msg);
  nlohmann::json initialize(const nlohmann::json& params);
  nlohmann::json tools_list() const;
  nlohmann::json tools_call(const nlohmann::json& params, bool& has_error, int& err_code, std::string& err_msg);
  nlohmann::json run_tool(const ToolDef& tool, const nlohmann::json& args);
  nlohmann::json run_command(const std::string& command, const nlohmann::json& args);
  nlohmann::json run_meta(const ToolDef& tool, const nlohmann::json& args);
  nlohmann::json text_result(std::string text, bool is_error) const;
  nlohmann::json error_result(const Result& r) const;
  nlohmann::json value_result(const Result& r) const;
  std::string guide_text(const nlohmann::json& args) const;

  McpOptions opt_;
  NullMcpRuntime null_runtime_;
  IMcpRuntime* runtime_;
  Registry registry_;
  Journal journal_{registry_};
  Scene scene_;
  Project project_;
  Context ctx_;
  ToolTable tools_;
  std::vector<GuideTopic> guides_;
  bool started_ = false;
  std::string protocol_ = kLatestProtocol;  // what initialize agreed on
};

// `kinex --mcp <project_dir>`: serves on the process stdin/stdout. Before serving,
// the real stdout is moved to a private handle and fd 1 is pointed at stderr, so
// stray prints can never corrupt the protocol stream. Returns the exit code.
// runtime: screenshot/playtest/predict backend (nullptr = not available in this build);
// it must outlive the call.
int run_stdio_server(const std::filesystem::path& project_dir, IMcpRuntime* runtime = nullptr);
// argv-level entry for `kinex --mcp <project_dir>` (argv[2]; UTF-16 command line on Windows).
int mcp_main(int argc, char** argv, IMcpRuntime* runtime = nullptr);

// Standard base64 (RFC 4648) for image content.
std::string base64_encode(const std::uint8_t* data, std::size_t size);

}  // namespace d3::mcp
