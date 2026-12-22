// splash.* commands: read and change the project's "Made with Kinex" splash settings
// (stored in kinex.project.json, saved by project.save). Pictures of the splash come
// from the MCP `screenshot` tool / render.screenshot with `splash`, or `kinex shot --splash`.
#include "splash/splash_commands.h"

#include "commands/registry.h"
#include "scene/project.h"
#include "splash/splash.h"

namespace d3 {

using nlohmann::json;

namespace {

Result need_project(Context& ctx) {
  if (!ctx.project) return Result::failure("NoProject", "this session has no project slot");
  return Result::success();
}

// The project's settings (invalid stored JSON -> defaults; load_project_file rejects it anyway).
splash::Settings current(const Context& ctx) {
  splash::Settings s;
  std::string err;
  if (ctx.project && ctx.project->splash.is_object()) splash::apply_json(ctx.project->splash, s, err);
  return s;
}

json describe(const splash::Settings& s) {
  return json{{"settings", splash::to_json(s)},
              {"duration", splash::duration(s)},
              {"outro_start", splash::outro_start(s)},
              {"skip_after", splash::kSkipAfter}};
}

const json& result_schema() {
  static const json r = json::parse(R"({"type":"object","properties":{"settings":{"type":"object"},)"
                                    R"("duration":{"type":"number"},"outro_start":{"type":"number"},)"
                                    R"("skip_after":{"type":"number"}}})");
  return r;
}

}  // namespace

void register_splash_commands(Registry& reg) {
  reg.add(CommandDesc{
      "splash.get", "splash",
      "The project's \"Made with Kinex\" splash settings (style, palette, colours, font, subtitle, trail, demo-game "
      "line...) and the timeline: total duration, when the fade-out starts, when the player may skip it.",
      json{{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}}, result_schema(), {},
      false,
      [](Context& ctx, const json&) {
        if (Result r = need_project(ctx); !r.ok) return r;
        return Result::success(describe(current(ctx)));
      },
      nullptr});

  reg.add(CommandDesc{
      "splash.list", "splash", "Splash styles and colour palettes to choose from (ids for splash.set).",
      json{{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"styles":{"type":"array"},"palettes":{"type":"array"}}})"), {},
      false,
      [](Context&, const json&) {
        json st = json::array(), pal = json::array();
        for (const splash::StyleInfo& s : splash::styles())
          st.push_back(json{{"id", s.id}, {"name", s.name}, {"description", s.description}});
        for (const splash::Palette& p : splash::palettes())
          pal.push_back(json{{"id", p.id},
                             {"name", p.name},
                             {"bg", splash::hex_color(p.bg)},
                             {"fg", splash::hex_color(p.fg)},
                             {"sub", splash::hex_color(p.sub)},
                             {"accent", splash::hex_color(p.acc)}});
        return Result::success(json{{"styles", st}, {"palettes", pal}});
      },
      nullptr});

  json set_schema = splash::settings_schema();
  set_schema["properties"]["reset"] =
      json{{"type", "boolean"}, {"description", "start from the engine defaults before applying the other fields"}};
  reg.add(CommandDesc{
      "splash.set", "splash",
      "Change the splash settings; only the given fields change (reset: true starts from the defaults). "
      "demo_game: true adds the bottom line \"KINEX: DEMONSTRATION GAME\" (the owner's demo games). Undoable; "
      "saved by project.save. See a frame with the screenshot tool's `splash` argument.",
      set_schema, result_schema(), {"project.write"}, true,
      [](Context& ctx, const json& p) {
        if (Result r = need_project(ctx); !r.ok) return r;
        splash::Settings s = p.value("reset", false) ? splash::Settings{} : current(ctx);
        json fields = p;
        fields.erase("reset");
        std::string err;
        if (!splash::apply_json(fields, s, err)) return Result::failure("InvalidParams", err);
        ctx.undo_data = json{{"previous", ctx.project->splash}};
        ctx.project->splash = splash::to_json(s);
        return Result::success(describe(s));
      },
      [](Context& ctx, const json& u) {
        if (Result r = need_project(ctx); !r.ok) return r;
        ctx.project->splash = u.value("previous", json());
        return Result::success();
      }});
}

}  // namespace d3
