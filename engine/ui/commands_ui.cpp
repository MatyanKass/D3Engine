// ui.* commands: create UI elements, read the computed layout, hit test, click a
// button the way a player would, measure text. UI elements are ordinary entities with
// UiRect + UiPanel/UiText/UiButton/UiLayout components (scene.set edits them).
#include <string>

#include "commands/registry.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "text/font.h"
#include "ui/ui.h"
#include "ui/ui_commands.h"

namespace d3 {

using nlohmann::json;

namespace {

json vec2_schema(const char* doc, double mn, double mx) {
  return json{{"type", "array"},
              {"items", json{{"type", "number"}, {"minimum", mn}, {"maximum", mx}}},
              {"minItems", 2},
              {"maxItems", 2},
              {"description", doc}};
}
json color_schema(const char* doc) {
  return json{{"type", "array"},
              {"items", json{{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}},
              {"minItems", 4},
              {"maxItems", 4},
              {"description", doc}};
}
json viewport_props() {
  return json{{"width", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 16384},
                             {"description", "target width in px; default: the game's viewport (1280)"}}},
              {"height", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 16384},
                              {"description", "target height in px; default: the game's viewport (720)"}}}};
}
void viewport_of(const Context& ctx, const json& p, float& w, float& h) {
  w = ctx.input ? float(ctx.input->viewport_width()) : 1280.0f;
  h = ctx.input ? float(ctx.input->viewport_height()) : 720.0f;
  if (p.contains("width")) w = p["width"].get<float>();
  if (p.contains("height")) h = p["height"].get<float>();
}
const char* kind_of(const Entity& e) {
  if (e.ui_button) return "button";
  if (e.ui_text) return "text";
  if (e.ui_panel) return "panel";
  return "group";
}
Result no_scene() { return Result::failure("NoScene", "this session has no scene"); }

}  // namespace

void register_ui_commands(Registry& reg) {
  json add_props{
      {"kind", json{{"type", "string"}, {"enum", {"panel", "text", "button"}}, {"description", "what to create"}}},
      {"name", json{{"type", "string"}, {"maxLength", 128}}},
      {"parent", json{{"type", "integer"}, {"minimum", 0}, {"description", "parent UI element; 0 = the screen"}}},
      {"anchor", vec2_schema("point of the parent rect 0..1 (0,0 top-left)", -10, 10)},
      {"pivot", vec2_schema("point of this rect put at the anchor, 0..1", -10, 10)},
      {"offset", vec2_schema("px from the anchor", -1e6, 1e6)},
      {"size", vec2_schema("px; 0 = fill the parent on that axis", 0, 1e6)},
      {"text", json{{"type", "string"}, {"maxLength", 1024}, {"description", "text / button label"}}},
      {"font_size", json{{"type", "number"}, {"minimum", 1}, {"maximum", 1000}, {"description", "em size, px"}}},
      {"color", color_schema("panel/button background or text colour, RGBA")},
      {"align", json{{"type", "string"}, {"enum", {"left", "center", "right"}}}},
      {"layout", json{{"type", "string"}, {"enum", {"none", "vertical", "horizontal"}},
                      {"description", "panel: stack its children"}}},
      {"spacing", json{{"type", "number"}, {"minimum", 0}, {"maximum", 1e5}}},
      {"padding", json{{"type", "number"}, {"minimum", 0}, {"maximum", 1e5}}}};
  reg.add(CommandDesc{
      "ui.add", "ui",
      "Create a UI element (an entity with UiRect + UiPanel/UiText/UiButton, optionally UiLayout) on the screen "
      "or inside a parent element. Pixels, origin top-left, Y down; pos = parent.pos + anchor*parent.size + offset "
      "- pivot*size. Example: {kind:\"button\", name:\"Play\", text:\"Play\", anchor:[0.5,0.5], pivot:[0.5,0.5], "
      "size:[200,48]}. Buttons send kinex.UiClick(id, name) to scripts. Undo removes it.",
      json{{"type", "object"}, {"properties", add_props}, {"required", {"kind"}}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"id":{"type":"integer"},"entity":{"type":"object"}}})"),
      {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.registry) return Result::failure("NoSession", "no registry");
        const CommandDesc* create = ctx.registry->find("scene.create_entity");
        if (!create) return Result::failure("NotAvailable", "scene.create_entity is not registered");
        const std::string kind = p["kind"].get<std::string>();
        json rect = json::object();
        for (const char* k : {"anchor", "pivot", "offset", "size"})
          if (p.contains(k)) rect[k] = p[k];
        if (!p.contains("size")) rect["size"] = kind == "panel" ? json::array({300, 200}) : json::array({160, 40});
        json comps{{"UiRect", rect}};
        const json text = p.value("text", json(""));
        if (kind == "panel") {
          comps["UiPanel"] = p.contains("color") ? json{{"color", p["color"]}} : json::object();
          const std::string lay = p.value("layout", std::string("none"));
          if (lay != "none") {
            json l{{"direction", lay}};
            if (p.contains("spacing")) l["spacing"] = p["spacing"];
            if (p.contains("padding")) {
              const double v = p["padding"].get<double>();
              l["padding"] = json::array({v, v, v, v});
            }
            comps["UiLayout"] = l;
          }
          if (!text.get<std::string>().empty()) comps["UiText"] = json{{"text", text}, {"align", p.value("align", "center")}};
        } else if (kind == "text") {
          json t{{"text", text}, {"align", p.value("align", "left")}};
          if (p.contains("color")) t["color"] = p["color"];
          if (p.contains("font_size")) t["size"] = p["font_size"];
          comps["UiText"] = t;
        } else {
          json b{{"text", text}};
          if (p.contains("color")) b["color"] = p["color"];
          if (p.contains("font_size")) b["size"] = p["font_size"];
          comps["UiButton"] = b;
        }
        json cp{{"name", p.value("name", kind)}, {"components", comps}};
        if (p.contains("parent") && p["parent"].get<EntityId>() != kNoEntity) cp["parent"] = p["parent"];
        return create->run(ctx, cp);  // undo: scene.create_entity's undo (same undo_data)
      },
      [](Context& ctx, const json& data) {
        const CommandDesc* create = ctx.registry ? ctx.registry->find("scene.create_entity") : nullptr;
        if (!create || !create->undo) return Result::failure("NotAvailable", "cannot undo");
        return create->undo(ctx, data);
      }});

  reg.add(CommandDesc{
      "ui.layout", "ui",
      "Where every visible UI element is on screen (px, origin top-left, Y down) for a target size, in draw order "
      "(later = on top), with kind and button state.",
      json{{"type", "object"}, {"properties", viewport_props()}, {"additionalProperties", false}},
      json{{"type", "object"}}, {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        float w = 0, h = 0;
        viewport_of(ctx, p, w, h);
        std::vector<UiNode> nodes;
        layout_ui(*ctx.scene, w, h, nodes);
        json arr = json::array();
        for (const UiNode& n : nodes) {
          const Entity& e = *ctx.scene->find(n.id);
          json j{{"id", n.id}, {"name", e.name}, {"kind", kind_of(e)}, {"rect", json::array({n.x, n.y, n.w, n.h})},
                 {"depth", n.depth}};
          if (e.ui_button)
            j["button"] = json{{"hovered", e.ui_button->hovered}, {"pressed", e.ui_button->pressed},
                               {"disabled", e.ui_button->disabled}};
          arr.push_back(std::move(j));
          if (arr.size() >= 2000) break;
        }
        return Result::success(json{{"width", w}, {"height", h}, {"elements", arr}});
      },
      nullptr});

  reg.add(CommandDesc{
      "ui.hit", "ui", "The topmost UI element (and button) at a screen point (px).",
      [] {
        json props = viewport_props();
        props["x"] = json{{"type", "number"}, {"minimum", -1e6}, {"maximum", 1e6}};
        props["y"] = json{{"type", "number"}, {"minimum", -1e6}, {"maximum", 1e6}};
        return json{{"type", "object"}, {"properties", props}, {"required", {"x", "y"}}, {"additionalProperties", false}};
      }(),
      json{{"type", "object"}}, {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        float w = 0, h = 0;
        viewport_of(ctx, p, w, h);
        std::vector<UiNode> nodes;
        layout_ui(*ctx.scene, w, h, nodes);
        const float x = p["x"].get<float>(), y = p["y"].get<float>();
        return Result::success(json{{"element", ui_hit(*ctx.scene, nodes, x, y, false)},
                                    {"button", ui_hit(*ctx.scene, nodes, x, y, true)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "ui.click", "ui",
      "Click a UI element like a player: schedules a left click at its centre (input.inject) in the running game; "
      "the click happens during the next steps (press, release one step later).",
      json{{"type", "object"},
           {"properties", {{"id", json{{"type", "integer"}, {"minimum", 1}}},
                           {"at", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000},
                                       {"description", "step offset; 0 = the next step"}}}}},
           {"required", {"id"}},
           {"additionalProperties", false}},
      json{{"type", "object"}}, {"input.inject"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        if (!ctx.input)
          return Result::failure("NoInput", "ui.click needs a running world (kinex run, or the MCP playtest)");
        std::vector<UiNode> nodes;
        layout_ui(*ctx.scene, float(ctx.input->viewport_width()), float(ctx.input->viewport_height()), nodes);
        const EntityId id = p["id"].get<EntityId>();
        for (const UiNode& n : nodes) {
          if (n.id != id) continue;
          const float x = n.x + n.w * 0.5f, y = n.y + n.h * 0.5f;
          const json ev{{"type", "click"}, {"x", x}, {"y", y}, {"at", p.value("at", 0)}};
          return ctx.registry->call(ctx, "input.inject", json{{"events", json::array({ev})}}, ctx.author).ok
                     ? Result::success(json{{"x", x}, {"y", y}})
                     : Result::failure("InputError", "could not schedule the click");
        }
        return Result::failure("NotFound", "entity " + std::to_string(id) + " is not a visible UI element");
      },
      nullptr});

  reg.add(CommandDesc{
      "ui.measure_text", "ui",
      "Size of a text box (width, height, lines) for a font size; the same layout UiText/Text use.",
      json{{"type", "object"},
           {"properties",
            {{"text", json{{"type", "string"}, {"maxLength", 4096}}},
             {"size", json{{"type", "number"}, {"minimum", 0.001}, {"maximum", 1e4}, {"description", "em size"}}},
             {"font", json{{"type", "string"}, {"maxLength", 256}}},
             {"wrap_width", json{{"type", "number"}, {"minimum", 0}, {"maximum", 1e6}}}}},
           {"required", {"text", "size"}},
           {"additionalProperties", false}},
      json{{"type", "object"}}, {}, false,
      [](Context& ctx, const json& p) {
        std::string err;
        const std::filesystem::path root = ctx.project ? ctx.project->dir : ctx.fs_root;
        const text::FontAtlas* f = text::font_by_name(p.value("font", std::string()), root, err);
        if (!f) return Result::failure("FontError", err);
        text::TextLayout l;
        text::layout_text(*f, p["text"].get<std::string>(), p["size"].get<float>(), text::Align::Left,
                          p.value("wrap_width", 0.0f), l);
        return Result::success(json{{"width", l.width}, {"height", l.height}, {"lines", l.lines}});
      },
      nullptr});
}

}  // namespace d3
