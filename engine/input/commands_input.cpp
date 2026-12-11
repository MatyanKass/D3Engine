// input.* commands: the input of the running world for scripts, MCP and tools.
// They need Context::input (a running simulation); without one they answer NoInput.
// Effects: "input.write" (bindings, recording; scripts may use it) and
// "input.inject" (fake events; MCP and tests, never scripts).
#include <string>
#include <vector>

#include "commands/registry.h"
#include "input/input.h"
#include "input/input_commands.h"
#include "mcp/runtime.h"
#include "mcp/tools_from_registry.h"
#include "scene/scene.h"
#include "script/script_common.h"

namespace d3 {

using nlohmann::json;

namespace {

Result no_input() {
  return Result::failure("NoInput",
                         "input needs a running world (kinex run, or the MCP playtest: playtest_step starts it)");
}

json obj(std::initializer_list<std::pair<const char*, json>> props, std::vector<const char*> required = {}) {
  json p = json::object();
  for (const auto& [k, v] : props) p[k] = v;
  json s{{"type", "object"}, {"properties", p}, {"additionalProperties", false}};
  if (!required.empty()) s["required"] = required;
  return s;
}

json str(const char* doc, int max = 64) { return json{{"type", "string"}, {"maxLength", max}, {"description", doc}}; }

const json kEdgeResult = json::parse(
    R"({"type":"object","properties":{"down":{"type":"boolean"},"pressed":{"type":"boolean"},"released":{"type":"boolean"}}})");

json mouse_json(const Context& ctx) {
  const InputSystem& in = *ctx.input;
  const vec2 m = in.mouse();
  json j{{"x", m.x}, {"y", m.y}, {"wheel", json::array({in.wheel().x, in.wheel().y})}};
  if (ctx.scene) {
    const vec2 w = screen_to_world(screen_view_of(*ctx.scene), m, in.viewport_width(), in.viewport_height());
    j["world"] = json::array({w.x, w.y});
  }
  json buttons = json::object();
  for (int b = 1; b <= 5; ++b)
    buttons[mouse_button_name(b)] = json{{"down", in.mouse_down(b)}, {"pressed", in.mouse_pressed(b)},
                                         {"released", in.mouse_released(b)}};
  j["buttons"] = buttons;
  return j;
}

json touches_json(const InputSystem& in) {
  json arr = json::array();
  for (const auto& t : in.touches())
    arr.push_back(json{{"id", t.id},
                       {"x", t.pos.x},
                       {"y", t.pos.y},
                       {"phase", t.phase == InputEvent::Phase::Began   ? "began"
                                 : t.phase == InputEvent::Phase::Moved ? "moved"
                                                                       : "ended"}});
  return arr;
}

json pad_json(const InputSystem& in, int pad) {
  json buttons = json::array(), axes = json::object();
  for (int b = 0; b < InputSystem::kPadButtons; ++b)
    if (pad_button_name(b) && in.pad_down(pad, b)) buttons.push_back(pad_button_name(b));
  for (int a = 0; a < InputSystem::kPadAxes; ++a) axes[pad_axis_name(a)] = in.pad_axis(pad, a);
  return json{{"pad", pad}, {"buttons_down", buttons}, {"axes", axes}};
}

Result key_lookup(const json& p, int& code) {
  const std::string k = p["key"].get<std::string>();
  code = key_code(k);
  if (code < 0) return Result::failure("InvalidParams", "unknown key '" + k + "' (input.keys lists the names)");
  return Result::success();
}

}  // namespace

void register_input_script_events() {
  using A = ScriptEventArg;
  const auto add = [](const std::string& name, const std::string& doc, std::vector<ScriptEventArg> args) {
    if (find_script_event(name)) return;  // registered by an earlier registry
    ScriptEventDesc d;
    d.name = name;
    d.scope = ScriptEventDesc::Scope::Global;
    d.doc = doc;
    d.args = std::move(args);
    add_script_event(std::move(d));
  };
  const std::string order = " Input events come at the start of a step, before physics, Touched and Heartbeat.";
  const A x{"x", "number", "px", "from the left"};
  const A y{"y", "number", "px", "from the top (Y down)"};
  const A button{"button", "string", "", "left | right | middle | x1 | x2"};
  add("KeyDown", "A key went down (held keys do not repeat)." + order,
      {A{"key", "string", "", "key name: \"Space\", \"A\", \"Left\", ..."}});
  add("KeyUp", "A key went up." + order, {A{"key", "string", "", "key name"}});
  add("MouseDown", "A mouse button went down." + order, {button, x, y});
  add("MouseUp", "A mouse button went up." + order, {button, x, y});
  add("MouseMove", "The mouse moved (at most once per step, final position)." + order, {x, y});
  add("Wheel", "The mouse wheel turned." + order,
      {A{"dx", "number", "", "horizontal notches"}, A{"dy", "number", "", "vertical notches (up > 0)"}});
  add("Touch", "A finger touched, moved or lifted." + order,
      {A{"id", "integer", "", "finger id"}, A{"phase", "string", "", "began | moved | ended"}, x, y});
  add("Action", "A named action (input.bind, input.json) went down or up." + order,
      {A{"name", "string", "", "action name"}, A{"down", "boolean", "", "true = went down, false = went up"},
       A{"value", "number", "", "0..1, the largest of its sources"}});
  add("UiClick", "A UI button was clicked (pressed and released on it); after the input events of the step.",
      {A{"id", "integer", "", "entity id of the button"}, A{"name", "string", "", "entity name of the button"}});
}

void register_input_commands(Registry& reg) {
  register_input_script_events();
  const json key_param = obj({{"key", str("key name: Space, A..Z, 0..9, Left, Right, Up, Down, Enter, Escape, "
                                          "LeftShift, F1..F12 ... (input.keys)")}},
                             {"key"});

  reg.add(CommandDesc{"input.keys", "input", "All key names input.* accepts (USB HID order).",
                      obj({}), json{{"type", "object"}}, {}, false,
                      [](Context&, const json&) { return Result::success(json{{"keys", key_names()}}); }, nullptr});

  reg.add(CommandDesc{"input.key", "input",
                      "A key in this step: down = held now, pressed/released = went down/up during this step "
                      "(a tap inside one step is both).",
                      key_param, kEdgeResult, {}, false,
                      [](Context& ctx, const json& p) {
                        if (!ctx.input) return no_input();
                        int code = 0;
                        if (Result r = key_lookup(p, code); !r.ok) return r;
                        return Result::success(json{{"down", ctx.input->key_down(code)},
                                                    {"pressed", ctx.input->key_pressed(code)},
                                                    {"released", ctx.input->key_released(code)}});
                      },
                      nullptr});

  reg.add(CommandDesc{"input.mouse", "input",
                      "Mouse in this step: screen position (pixels, origin top-left, Y down), world position under "
                      "the scene's first camera (m), buttons (down/pressed/released) and the wheel of this step.",
                      obj({}), json{{"type", "object"}}, {}, false,
                      [](Context& ctx, const json&) {
                        if (!ctx.input) return no_input();
                        return Result::success(mouse_json(ctx));
                      },
                      nullptr});

  reg.add(CommandDesc{"input.touches", "input",
                      "Fingers on the screen in this step: id, position (pixels) and phase (began, moved, ended; an "
                      "ended finger is listed for the step it lifted).",
                      obj({}), json{{"type", "object"}}, {}, false,
                      [](Context& ctx, const json&) {
                        if (!ctx.input) return no_input();
                        return Result::success(json{{"touches", touches_json(*ctx.input)}});
                      },
                      nullptr});

  reg.add(CommandDesc{"input.gamepad", "input",
                      "Gamepad state: buttons held and axes (-1..1; triggers 0..1). pad = slot 0..3.",
                      obj({{"pad", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 3}}}}), json{{"type", "object"}},
                      {}, false,
                      [](Context& ctx, const json& p) {
                        if (!ctx.input) return no_input();
                        return Result::success(pad_json(*ctx.input, p.value("pad", 0)));
                      },
                      nullptr});

  reg.add(CommandDesc{"input.state", "input",
                      "Everything input knows in this step: keys held, mouse, touches, gamepads, viewport, step.",
                      obj({}), json{{"type", "object"}}, {}, false,
                      [](Context& ctx, const json&) {
                        if (!ctx.input) return no_input();
                        const InputSystem& in = *ctx.input;
                        json keys = json::array();
                        for (int c = 0; c < InputSystem::kKeys; ++c)
                          if (in.key_down(c) && key_name(c)) keys.push_back(key_name(c));
                        json pads = json::array();
                        for (int p = 0; p < InputSystem::kPads; ++p) pads.push_back(pad_json(in, p));
                        return Result::success(json{{"step", in.current_step()},
                                                    {"keys_down", keys},
                                                    {"mouse", mouse_json(ctx)},
                                                    {"touches", touches_json(in)},
                                                    {"gamepads", pads},
                                                    {"viewport", json::array({in.viewport_width(), in.viewport_height()})},
                                                    {"pending_events", in.pending()}});
                      },
                      nullptr});

  reg.add(CommandDesc{"input.action", "input",
                      "A named action (input.bind): value 0..1 (max of its sources), down (value >= 0.5), "
                      "pressed/released during this step.",
                      obj({{"name", str("action name")}}, {"name"}),
                      json::parse(R"({"type":"object","properties":{"value":{"type":"number"},"down":{"type":"boolean"},"pressed":{"type":"boolean"},"released":{"type":"boolean"}}})"),
                      {}, false,
                      [](Context& ctx, const json& p) {
                        if (!ctx.input) return no_input();
                        const std::string n = p["name"].get<std::string>();
                        if (!ctx.input->bindings().count(n))
                          return Result::failure("NotFound", "no action '" + n + "' (input.bind creates it)");
                        return Result::success(json{{"value", ctx.input->action_value(n)},
                                                    {"down", ctx.input->action_down(n)},
                                                    {"pressed", ctx.input->action_pressed(n)},
                                                    {"released", ctx.input->action_released(n)}});
                      },
                      nullptr});

  reg.add(CommandDesc{
      "input.bind", "input",
      "Bind an action to input sources (replaces its sources; an empty list removes the action). Sources: key:<Key>, "
      "mouse:left|right|middle|x1|x2, gamepad:<button> (a b x y back guide start leftstick rightstick leftshoulder "
      "rightshoulder dpup dpdown dpleft dpright), gamepad:<axis>+ or - (leftx lefty rightx righty lefttrigger "
      "righttrigger), touch:any. Project defaults load from input.json {\"actions\": {...}}.",
      obj({{"action", str("action name")},
           {"sources", json{{"type", "array"}, {"items", str("source")}, {"maxItems", 16}}}},
          {"action", "sources"}),
      json{{"type", "object"}}, {"input.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.input) return no_input();
        std::string err;
        if (!ctx.input->bind(p["action"].get<std::string>(), p["sources"].get<std::vector<std::string>>(), err))
          return Result::failure("InvalidParams", err);
        return Result::success(json{{"action", p["action"]}, {"sources", p["sources"]}});
      },
      nullptr});

  reg.add(CommandDesc{"input.bindings", "input", "All actions and their sources.", obj({}), json{{"type", "object"}},
                      {}, false,
                      [](Context& ctx, const json&) {
                        if (!ctx.input) return no_input();
                        return Result::success(json{{"actions", ctx.input->bindings()}});
                      },
                      nullptr});

  reg.add(CommandDesc{
      "input.inject", "input",
      "Schedule input events as if a player made them (tests, MCP playtests, replays). Each event has a step "
      "offset `at` (0 = the next step). Events are applied at the start of their step, in list order, exactly like "
      "real input, so the same list replays the same game. Types: key, tap, mouse_move, mouse_button, click, wheel, "
      "touch, pad_button, pad_axis, viewport. Example: [{\"type\":\"tap\",\"key\":\"Space\"}, "
      "{\"type\":\"click\",\"x\":640,\"y\":360,\"at\":10}].",
      obj({{"events", json{{"type", "array"}, {"items", input_event_schema()}, {"maxItems", 10000}}}}, {"events"}),
      json::parse(R"({"type":"object","properties":{"scheduled":{"type":"integer"},"first_step":{"type":"integer"},"last_step":{"type":"integer"}}})"),
      {"input.inject"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.input) return no_input();
        std::vector<TimedInputEvent> evs;
        std::string err;
        for (std::size_t i = 0; i < p["events"].size(); ++i)
          if (!input_events_from_json(p["events"][i], evs, err))
            return Result::failure("InvalidParams", "events[" + std::to_string(i) + "]: " + err);
        const std::uint64_t base = ctx.input->current_step() + 1;
        std::uint64_t first = UINT64_MAX, last = 0;
        for (const TimedInputEvent& t : evs) {
          if (!ctx.input->schedule(t.event, base + t.at))
            return Result::failure("TooMany", "the input queue is full (" + std::to_string(InputSystem::kMaxPending) +
                                                  " pending events)");
          first = std::min(first, base + t.at);
          last = std::max(last, base + t.at);
        }
        json v{{"scheduled", evs.size()}};
        if (!evs.empty()) {
          v["first_step"] = first;
          v["last_step"] = last;
        }
        return Result::success(v);
      },
      nullptr});

  reg.add(CommandDesc{"input.record", "input",
                      "Record input: start = keep every input event applied from now on (with its step); stop = "
                      "end and return the events [{step, type, ...}]. Scheduling them at the same steps "
                      "(input.inject with at = step - current step - 1, or InputSystem::schedule) replays the run.",
                      obj({{"action", json{{"type", "string"}, {"enum", {"start", "stop"}}}}}, {"action"}),
                      json{{"type", "object"}}, {"input.write"}, false,
                      [](Context& ctx, const json& p) {
                        if (!ctx.input) return no_input();
                        if (p["action"] == "start") {
                          ctx.input->start_recording();
                          return Result::success(json{{"step", ctx.input->current_step()}});
                        }
                        ctx.input->stop_recording();
                        return Result::success(json{{"events", ctx.input->recording_json()}});
                      },
                      nullptr});

}

json playtest_step_schema() {
  json s = mcp::steps_schema(1);
  s["properties"]["input"] = json{{"type", "array"},
                                  {"items", input_event_schema()},
                                  {"maxItems", 10000},
                                  {"description",
                                   "input events to play during these steps (input.inject format; at = step offset, "
                                   "0 = the first step of this call)"}};
  return s;
}

Result inject_playtest_input(Context& ctx, const json& events) {
  if (events.is_null() || (events.is_array() && events.empty())) return Result::success();
  if (ctx.runtime) {
    if (Result r = ctx.runtime->ensure_simulation(ctx); !r.ok) return r;
  }
  if (!ctx.registry) return Result::failure("NoSession", "no registry");
  return ctx.registry->call(ctx, "input.inject", json{{"events", events}}, ctx.author);
}

}  // namespace d3
