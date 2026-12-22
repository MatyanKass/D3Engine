// playtest.*, logs.read and render.screenshot: the running game as registry commands,
// so that the editor, MCP and the manifest see the same actions (spec 4.1: no action
// that only one kind of user has). They need a runtime behind the session
// (Context::runtime); without one they answer NotAvailable. Effect "sim.control" is
// never granted to scripts: a script must not step or reset the world it runs in.
#include <filesystem>
#include <fstream>
#include <string>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "core/log.h"
#include "core/paths.h"
#include "input/input_commands.h"
#include "mcp/runtime.h"
#include "mcp/tools_from_registry.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

Result no_runtime(const char* what) {
  return Result::failure("NotAvailable", std::string(what) + " needs a running game behind this session (kinex --mcp "
                                                             "with the render/physics runtime); this session has none");
}

}  // namespace

void register_playtest_commands(Registry& reg) {
  reg.add(CommandDesc{
      "playtest.step", "playtest",
      "Advance the playtest simulation by N fixed steps (input, physics, Touched, Heartbeat), optionally playing "
      "`input` events (input.inject format) during them. The first call starts the "
      "simulation and runs the project's scripts. Bodies move in the scene itself; playtest.reset puts them back.",
      playtest_step_schema(), json{{"type", "object"}}, {"sim.control"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.runtime) return no_runtime("playtest.step");
        if (Result r = inject_playtest_input(ctx, p.value("input", json())); !r.ok) return r;  // engine/input
        return ctx.runtime->step(ctx, p.value("steps", 1));
      },
      nullptr});

  reg.add(CommandDesc{
      "playtest.predict", "playtest",
      "Simulate N steps ahead on a copy of the world; the scene, the running simulation and the journal are not "
      "changed. Physics only, scripts do not run.",
      mcp::steps_schema(60), json{{"type", "object"}}, {"sim.control"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.runtime) return no_runtime("playtest.predict");
        return ctx.runtime->predict(ctx, p.value("steps", 60));
      },
      nullptr});

  reg.add(CommandDesc{
      "playtest.reset", "playtest",
      "Stop the playtest and return the scene to what it was when the playtest started, like Stop in an "
      "editor's play mode: body poses, what scripts changed and edits made during the playtest are all "
      "discarded. Use it before project.save or more editing; the simulation changes the scene in place, "
      "outside the undo history.",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"was_running":{"type":"boolean"},"steps_discarded":{"type":"integer"},"edits_discarded":{"type":"integer"}}})"),
      {"sim.control", "scene.write"}, false,
      [](Context& ctx, const json&) {
        if (!ctx.runtime) return no_runtime("playtest.reset");
        return ctx.runtime->reset(ctx);
      },
      nullptr});

  reg.add(CommandDesc{
      "logs.read", "logs", "Recent engine log lines (errors, warnings, script output), oldest first.",
      mcp::logs_read_schema(),
      json::parse(R"({"type":"object","properties":{"lines":{"type":"array"},"text":{"type":"string"}}})"), {}, false,
      [](Context&, const json& p) {
        const std::size_t limit = p.value("limit", 100u);
        const std::string level = p.value("level", std::string("info"));
        std::vector<std::string> lines;
        for (auto& l : Log::recent(2048)) {
          if (level == "warn" && !(l.starts_with("[warn]") || l.starts_with("[error]"))) continue;
          if (level == "error" && !l.starts_with("[error]")) continue;
          lines.push_back(std::move(l));
        }
        if (lines.size() > limit) lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(limit));
        return Result::success(json{{"lines", lines}});
      },
      nullptr});

  {
    json schema = mcp::screenshot_schema();
    schema["properties"]["path"] = json{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024},
                                        {"description", "PNG file to write, inside the project folder"}};
    schema["required"] = json::array({"path"});
    reg.add(CommandDesc{
        "render.screenshot", "render",
        "Render the scene with the engine's renderer and write a PNG into the project folder. (Through MCP the "
        "`screenshot` tool returns the same picture as an image instead of a file.)",
        schema, json::parse(R"({"type":"object","properties":{"path":{"type":"string"},"bytes":{"type":"integer"}}})"),
        {"fs.write"}, false,
        [](Context& ctx, const json& p) {
          if (!ctx.runtime) return no_runtime("render.screenshot");
          fs::path file;
          std::string err;
          if (!resolve_inside(ctx.fs_root, p["path"].get<std::string>(), file, err))
            return Result::failure("PathOutsideProject", err);
          if (file.extension() != ".png") return Result::failure("InvalidParams", "params.path: must end in .png");
          json args = p;
          args.erase("path");
          std::vector<std::uint8_t> png;
          const Result r = ctx.runtime->screenshot_png(ctx, args, png);
          if (!r.ok) return r;
          std::error_code ec;
          fs::create_directories(file.parent_path(), ec);
          std::ofstream out(file, std::ios::binary);
          out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
          if (!out) return Result::failure("IoError", "cannot write '" + p["path"].get<std::string>() + "'");
          return Result::success(json{{"path", p["path"]}, {"bytes", png.size()}});
        },
        nullptr});
  }
}

}  // namespace d3
