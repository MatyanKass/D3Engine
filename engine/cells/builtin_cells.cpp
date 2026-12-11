// cells.* commands: edit and read the running cell world of a CellWorld2D component
// (Context::cells). Painting changes the running simulation and is not undoable (like
// physics.apply_impulse); cells.set_phases edits the component through scene.set, so it
// is saved with the scene and undoable.
#include <algorithm>
#include <cmath>
#include <string>

#include "cells/cell_sim.h"
#include "commands/builtin.h"
#include "commands/registry.h"
#include "scene/components.h"
#include "scene/project.h"
#include "script/script_common.h"
#include "scene/scene.h"

namespace d3 {

using nlohmann::json;

namespace {

json vec2_schema(const char* doc) {
  return json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
              {"description", doc}};
}
json units_schema() {
  return json{{"type", "string"}, {"enum", {"cells", "m"}},
              {"description", "what the coordinates are: cell indices (default) or world meters"}};
}
json material_schema() {
  return json{{"type", "string"}, {"maxLength", 64},
              {"description", "material name (cells.info lists them: sand, water, fire, wall, wood, oil, ...)"}};
}
json object(json props, std::vector<std::string> required = {}) {
  json s{{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
  if (!required.empty()) s["required"] = required;
  return s;
}
const json& any_result() {
  static const json r = json::parse(R"({"type":"object"})");
  return r;
}

Result no_cells() {
  return Result::failure("NoCellWorld",
                         "no running cell world: add a CellWorld2D component (D3 Physics build) and run the world "
                         "(kinex run / shot / playtest)");
}

// [x, y] in the given units -> cell indices. False: not finite.
bool to_cell(const ICellSim& c, const json& p, const char* key, int& x, int& y) {
  const double a = p[key][0].get<double>(), b = p[key][1].get<double>();
  if (!std::isfinite(a) || !std::isfinite(b)) return false;
  if (p.value("units", std::string("cells")) == "m") {
    c.cell_at({static_cast<float>(a), static_cast<float>(b)}, x, y);
  } else {
    x = static_cast<int>(std::clamp(std::floor(a), -1.0e8, 1.0e8));
    y = static_cast<int>(std::clamp(std::floor(b), -1.0e8, 1.0e8));
  }
  return true;
}

bool material_of(const ICellSim& c, const json& p, int& m, Result& err) {
  const std::string name = p.at("material").get<std::string>();
  m = c.find_material(name);
  if (m >= 0) return true;
  std::string known;
  for (const CellMaterialInfo& i : c.materials()) known += (known.empty() ? "" : ", ") + i.name;
  err = Result::failure("NotFound", "no material '" + name + "' (known: " + known + ")");
  return false;
}

const char* direction_name(int d) {
  static const char* names[4] = {"up", "right", "down", "left"};
  return names[d & 3];
}
json direction_schema() {
  return json{{"type", "string"}, {"enum", {"up", "right", "down", "left"}},
              {"description", "where a pump/conveyor moves what it carries"}};
}
int direction_of(const std::string& s) { return s == "up" ? 0 : s == "right" ? 1 : s == "down" ? 2 : 3; }

// "from" and optional "to" (default: the same cell) -> clipped loop over cells.
template <class F>
bool for_rect(const ICellSim& c, const json& p, F&& f) {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (!to_cell(c, p, "from", x0, y0)) return false;
  if (p.contains("to")) {
    if (!to_cell(c, p, "to", x1, y1)) return false;
  } else {
    x1 = x0, y1 = y0;
  }
  if (x0 > x1) std::swap(x0, x1);
  if (y0 > y1) std::swap(y0, y1);
  x0 = std::max(x0, 0), y0 = std::max(y0, 0);
  x1 = std::min(x1, c.width() - 1), y1 = std::min(y1, c.height() - 1);
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) f(x, y);
  return true;
}

json optimization_json(const Project& p) {
  const int o = std::clamp(p.cells_optimization, 0, 4);
  json j{{"optimization", kCellOptimizationNames[o]}, {"threads", p.cells_threads}, {"exact", o <= 1}};
  if (o >= 2) j["note"] = "может немного влиять на поведение (may change behaviour a little)";
  return j;
}

json probe_json(const CellProbe& p, int x, int y) {
  json j{{"cell", {x, y}}, {"inside", p.inside}};
  if (!p.inside) return j;
  j["material"] = p.name;
  j["temperature_k"] = float_json(p.temperature_k);
  j["pressure_atm"] = float_json(p.pressure_atm);
  j["humidity"] = float_json(p.humidity);
  j["radiation"] = float_json(p.radiation);
  if (p.direction >= 0) j["direction"] = direction_name(p.direction);
  if (!p.carried.empty()) j["carried"] = p.carried;
  return j;
}

void add(Registry& reg, const char* name, const char* doc, json params, std::vector<std::string> effects,
         std::function<Result(Context&, ICellSim&, const json&)> run) {
  reg.add(CommandDesc{name, "cells", doc, std::move(params), any_result(), std::move(effects), false,
                      [run](Context& ctx, const json& p) {
                        if (!ctx.cells) return no_cells();
                        ctx.touch(ctx.cells->entity());
                        return run(ctx, *ctx.cells, p);
                      },
                      nullptr});
}

}  // namespace

void register_cells_commands(Registry& reg) {
  if (!find_script_event("CellChanged")) {
    ScriptEventDesc d;
    d.name = "CellChanged";
    d.scope = ScriptEventDesc::Scope::Global;
    d.doc = "A cell inside the focus rectangle (cells.set_focus; none by default) changed its material: melted, "
            "froze, burned, reacted, was moved by a machine. After the physics step, before Touched; at most 256 "
            "per step.";
    d.args = {{"x", "integer", "", "cell column"},
              {"y", "integer", "", "cell row (0 = bottom)"},
              {"from", "string", "", "material before"},
              {"to", "string", "", "material after"}};
    add_script_event(std::move(d));
  }
  add(reg, "cells.info",
      "The running cell world: size, cell size, world position of its lower-left corner, materials (name, state, "
      "color), settings and the tick count.",
      object(json::object()), {}, [](Context&, ICellSim& c, const json&) {
        json mats = json::array();
        for (const CellMaterialInfo& m : c.materials()) {
          char color[12];
          std::snprintf(color, sizeof color, "#%06X", static_cast<unsigned>(m.color & 0xFFFFFFu));
          mats.push_back(json{{"name", m.name}, {"state", m.state}, {"color", color}});
        }
        json presets = json::array();
        for (const CellPresetInfo& p : c.presets())
          presets.push_back(json{{"id", p.id}, {"name", p.name_en}, {"name_ru", p.name_ru}, {"width", p.width},
                                 {"height", p.height}});
        const CellWorld2D& s = c.settings();
        return Result::success(json{{"entity", c.entity()},
                                    {"width", c.width()},
                                    {"height", c.height()},
                                    {"cell_size", float_json(c.cell_size())},
                                    {"origin", {float_json(c.origin().x), float_json(c.origin().y)}},
                                    {"ticks", c.stats().ticks},
                                    {"ticks_per_step", s.ticks_per_step},
                                    {"phases",
                                     {{"movement", s.movement},
                                      {"levels", s.levels},
                                      {"pressure", s.pressure},
                                      {"heat", s.heat},
                                      {"electricity", s.electricity},
                                      {"reactions", s.reactions},
                                      {"rules", s.rules},
                                      {"humidity", s.humidity},
                                      {"machines", s.machines}}},
                                    {"optimization", kCellOptimizationNames[std::clamp(c.optimization(), 0, 4)]},
                                    {"energy_j_per_m", c.energy_made()},
                                    {"power_w_per_m", c.power()},
                                    {"presets", std::move(presets)},
                                    {"materials", std::move(mats)}});
      });

  add(reg, "cells.paint",
      "Paint a material with a round brush (radius in cells; 0 = one cell) at a cell or a world point. Not undoable "
      "(changes the running simulation).",
      object({{"material", material_schema()},
              {"at", vec2_schema("brush center")},
              {"units", units_schema()},
              {"radius", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 256}, {"description", "cells"}}}},
             {"material", "at"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int m = 0, x = 0, y = 0;
        Result err;
        if (!material_of(c, p, m, err)) return err;
        if (!to_cell(c, p, "at", x, y)) return Result::failure("InvalidParams", "params.at: must be finite");
        return Result::success(json{{"cells_set", c.paint(m, x, y, p.value("radius", 0))}, {"cell", {x, y}}});
      });

  add(reg, "cells.erase",
      "Erase cells (make them air) with a round brush at a cell or a world point. Not undoable.",
      object({{"at", vec2_schema("brush center")},
              {"units", units_schema()},
              {"radius", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 256}, {"description", "cells"}}}},
             {"at"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int x = 0, y = 0;
        if (!to_cell(c, p, "at", x, y)) return Result::failure("InvalidParams", "params.at: must be finite");
        return Result::success(json{{"cells_set", c.paint(0, x, y, p.value("radius", 0))}, {"cell", {x, y}}});
      });

  add(reg, "cells.fill",
      "Fill a rectangle (corners included, clipped to the world) with a material; \"air\" erases. Not undoable.",
      object({{"material", material_schema()},
              {"from", vec2_schema("one corner")},
              {"to", vec2_schema("opposite corner")},
              {"units", units_schema()}},
             {"material", "from", "to"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int m = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        Result err;
        if (!material_of(c, p, m, err)) return err;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", c.fill(m, x0, y0, x1, y1)}});
      });

  add(reg, "cells.read",
      "What is in a cell (by cell or world point): material, temperature (K), pressure (atm: gas pressure, or the "
      "weight of the liquid/powder above), humidity (0..1), radiation, and for pumps/conveyors the direction and "
      "what they carry.",
      object({{"at", vec2_schema("cell or point")}, {"units", units_schema()}}, {"at"}), {},
      [](Context&, ICellSim& c, const json& p) {
        int x = 0, y = 0;
        if (!to_cell(c, p, "at", x, y)) return Result::failure("InvalidParams", "params.at: must be finite");
        return Result::success(probe_json(c.probe(x, y), x, y));
      });

  add(reg, "cells.stats",
      "Totals of the cell world: ticks, cells per state and per material, mass and heat per metre of depth, the "
      "deterministic state hash, terrain boxes given to the rigid bodies.",
      object(json::object()), {}, [](Context&, ICellSim& c, const json&) {
        const CellStats s = c.stats();
        char hash[24];
        std::snprintf(hash, sizeof hash, "0x%016llx", static_cast<unsigned long long>(s.hash));
        return Result::success(json{{"ticks", s.ticks},
                                    {"gas", s.by_state[0]},
                                    {"liquid", s.by_state[1]},
                                    {"powder", s.by_state[2]},
                                    {"solid", s.by_state[3]},
                                    {"by_material", s.by_material},
                                    {"mass_kg_per_m", s.mass_kg_per_m},
                                    {"heat_j_per_m", s.heat_j_per_m},
                                    {"terrain_boxes", s.terrain_boxes},
                                    {"hash", hash}});
      });

  add(reg, "cells.set_temperature",
      "Set the temperature of every cell in a rectangle (corners included). Hot gas has higher pressure (p = n T), "
      "so this is also how to make a pressure field. Not undoable.",
      object({{"from", vec2_schema("one corner")},
              {"to", vec2_schema("opposite corner")},
              {"units", units_schema()},
              {"kelvin", json{{"type", "number"}, {"minimum", 0.0}, {"maximum", 100000.0}, {"x-units", "K"},
                              {"description", "temperature"}}}},
             {"from", "to", "kelvin"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", c.set_temperature(x0, y0, x1, y1, p["kelvin"].get<float>())}});
      });

  add(reg, "cells.step",
      "Run the cell world for some ticks now (works while paused, i.e. ticks_per_step = 0). Bodies are not moved.",
      object({{"ticks", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 600}, {"description", "ticks (10 s at 60 Hz)"}}}},
             {"ticks"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        c.tick(p["ticks"].get<int>());
        return Result::success(json{{"ticks", c.stats().ticks}});
      });

  add(reg, "cells.set_phases",
      "Turn parts of the cell tick on or off (movement, liquid levels, gas pressure, heat, electricity, reactions = "
      "phase changes + burning, rules = contact reactions between materials, humidity, machines = pumps, "
      "conveyors, turbines, reactor parts) and set ticks per physics step (0 = paused). Edits the "
      "CellWorld2D component through scene.set: saved with the scene, undoable.",
      object({{"movement", json{{"type", "boolean"}}},
              {"levels", json{{"type", "boolean"}}},
              {"pressure", json{{"type", "boolean"}}},
              {"heat", json{{"type", "boolean"}}},
              {"electricity", json{{"type", "boolean"}}},
              {"reactions", json{{"type", "boolean"}}},
              {"rules", json{{"type", "boolean"}}},
              {"humidity", json{{"type", "boolean"}}},
              {"machines", json{{"type", "boolean"}}},
              {"ticks_per_step", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 8}}}}),
      {"scene.write"}, [](Context& ctx, ICellSim& c, const json& p) {
        if (!ctx.registry) return Result::failure("NoSession", "no command registry");
        if (p.empty()) return Result::success(json{{"changed", false}});
        const Result r = ctx.registry->call(ctx, "scene.set",
                                            json{{"id", c.entity()}, {"components", {{"CellWorld2D", p}}}}, ctx.author);
        if (!r.ok) return r;
        if (ctx.scene)
          if (const Entity* e = ctx.scene->find(c.entity()); e && e->cells) c.apply_settings(*e->cells);
        return Result::success(json{{"changed", true}});
      });

  add(reg, "cells.set_focus",
      "Watch a rectangle of cells: every material change inside it (melting, freezing, burning, reactions) fires "
      "kinex.CellChanged(x, y, from, to) in scripts (at most 256 per step). Without `from`/`to` the focus is "
      "cleared (the default: no events). Not saved.",
      object({{"from", vec2_schema("one corner")}, {"to", vec2_schema("opposite corner")}, {"units", units_schema()}}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        if (!p.contains("from") || !p.contains("to")) {
          c.set_focus(0, 0, -1, -1);
          return Result::success(json{{"focus", nullptr}});
        }
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        if (x0 > x1) std::swap(x0, x1);
        if (y0 > y1) std::swap(y0, y1);
        c.set_focus(x0, y0, x1, y1);
        return Result::success(json{{"focus", {{x0, y0}, {x1, y1}}}});
      });

  const json radius_schema = json{{"type", "integer"}, {"minimum", 0}, {"maximum", 256}, {"description", "cells"}};
  add(reg, "cells.paint_stroke",
      "Paint along a drag from `from` to `to` with a round brush: pumps and conveyors painted this way face along "
      "the drag (draw right, then up: the corner turns up). Call it per drag segment. Not undoable.",
      object({{"material", material_schema()},
              {"from", vec2_schema("where this segment of the drag starts")},
              {"to", vec2_schema("where it ends")},
              {"units", units_schema()},
              {"radius", radius_schema}},
             {"material", "from", "to"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int m = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        Result err;
        if (!material_of(c, p, m, err)) return err;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", c.paint_stroke(m, x0, y0, x1, y1, p.value("radius", 0))}});
      });

  add(reg, "cells.set_direction",
      "Turn pumps/conveyors (directional cells) in a cell or a rectangle (`to` optional) to face up/right/down/left. "
      "Not undoable.",
      object({{"from", vec2_schema("cell (or one corner)")},
              {"to", vec2_schema("opposite corner (optional)")},
              {"units", units_schema()},
              {"direction", direction_schema()}},
             {"from", "direction"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        const int d = direction_of(p["direction"].get<std::string>());
        int n = 0;
        if (!for_rect(c, p, [&](int x, int y) { n += c.set_direction(x, y, d) ? 1 : 0; }))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", n}});
      });

  add(reg, "cells.set_slowness",
      "Speed of carriers (pumps, conveyors) in a cell or a rectangle: they move every slowness+1 ticks (0 = one "
      "cell per tick). Not undoable.",
      object({{"from", vec2_schema("cell (or one corner)")},
              {"to", vec2_schema("opposite corner (optional)")},
              {"units", units_schema()},
              {"slowness", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 15}}}},
             {"from", "slowness"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        const int s = p["slowness"].get<int>();
        int n = 0;
        if (!for_rect(c, p, [&](int x, int y) { n += c.set_slowness(x, y, s) ? 1 : 0; }))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", n}});
      });

  add(reg, "cells.set_control",
      "Set a machine control channel (0..15), e.g. how far the control rods of a reactor are in (0 = out, "
      "1 = fully in). Returns the energy made by turbines so far. Not undoable.",
      object({{"channel", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 15}}},
              {"value", json{{"type", "number"}, {"minimum", 0.0}, {"maximum", 1.0}}}},
             {"channel", "value"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        c.set_control(p["channel"].get<int>(), p["value"].get<float>());
        return Result::success(json{{"channel", p["channel"]},
                                    {"value", float_json(c.control(p["channel"].get<int>()))},
                                    {"energy_j_per_m", c.energy_made()},
                                    {"power_w_per_m", c.power()}});
      });

  add(reg, "cells.set_pressure",
      "Set the gas pressure (atm) of the gas cells in a rectangle (other cells are left alone). Not undoable.",
      object({{"from", vec2_schema("one corner")},
              {"to", vec2_schema("opposite corner")},
              {"units", units_schema()},
              {"atm", json{{"type", "number"}, {"minimum", 0.0}, {"maximum", 1000.0}, {"x-units", "atm"}}}},
             {"from", "to", "atm"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", c.set_pressure(x0, y0, x1, y1, p["atm"].get<float>())}});
      });

  add(reg, "cells.set_humidity",
      "Set the humidity (0 = dry, 1 = soaked) of every cell in a rectangle. Not undoable.",
      object({{"from", vec2_schema("one corner")},
              {"to", vec2_schema("opposite corner")},
              {"units", units_schema()},
              {"humidity", json{{"type", "number"}, {"minimum", 0.0}, {"maximum", 1.0}}}},
             {"from", "to", "humidity"}),
      {"physics.write"}, [](Context&, ICellSim& c, const json& p) {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!to_cell(c, p, "from", x0, y0) || !to_cell(c, p, "to", x1, y1))
          return Result::failure("InvalidParams", "params.from/to: must be finite");
        return Result::success(json{{"cells_set", c.set_humidity(x0, y0, x1, y1, p["humidity"].get<float>())}});
      });

  add(reg, "cells.build_preset",
      "Replace the running cells with a ready-made scene (\"reactor\": the rea-box reactor plant, "
      "\"small-reactor\": a small reactor loop). The CellWorld2D takes the preset's size, cell size and heat speed "
      "(through scene.set: saved and undoable; undo gives an empty world of the old size). Not undoable as cells.",
      object({{"preset", json{{"type", "string"}, {"enum", {"reactor", "small-reactor"}}}}}, {"preset"}),
      {"physics.write", "scene.write"}, [](Context& ctx, ICellSim& c, const json& p) {
        if (!ctx.registry) return Result::failure("NoSession", "no command registry");
        std::string err;
        if (!c.build_preset(p["preset"].get<std::string>(), ctx.physics, err)) return Result::failure("InvalidParams", err);
        const CellWorld2D& s = c.settings();
        const Result r = ctx.registry->call(
            ctx, "scene.set",
            json{{"id", c.entity()},
                 {"components",
                  {{"CellWorld2D",
                    {{"width", s.width}, {"height", s.height}, {"cell_size", s.cell_size}, {"heat_speed", s.heat_speed}}}}}},
            ctx.author);
        if (!r.ok) return r;
        return Result::success(json{{"preset", p["preset"]}, {"width", s.width}, {"height", s.height},
                                    {"cell_size", float_json(s.cell_size)}});
      });

  reg.add(CommandDesc{
      "cells.set_optimization", "cells",
      "How hard the cell world works (project setting, saved by project.save, undoable): optimization off | light "
      "(default: quiet 16x16 tiles sleep, the same result bit for bit) | medium | strong | ultra (heat, humidity, "
      "pressure and liquid levels are computed less often: faster, but it may change behaviour a little - shown as "
      "\"может немного влиять на поведение\"); threads for gas pressure and heat (0 = all cores, the result is the "
      "same for any count). Works without a running world.",
      object({{"optimization", json{{"type", "string"}, {"enum", {"off", "light", "medium", "strong", "ultra"}}}},
              {"threads", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 256}}}}),
      any_result(), {"project.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.project) return Result::failure("NoProject", "this session has no project slot");
        ctx.undo_data = json{{"optimization", ctx.project->cells_optimization}, {"threads", ctx.project->cells_threads}};
        if (p.contains("optimization"))
          ctx.project->cells_optimization = cell_optimization_from_name(p["optimization"].get<std::string>());
        if (p.contains("threads")) ctx.project->cells_threads = p["threads"].get<int>();
        if (ctx.cells) ctx.cells->set_performance(ctx.project->cells_threads, ctx.project->cells_optimization);
        return Result::success(optimization_json(*ctx.project));
      },
      [](Context& ctx, const json& u) {
        if (!ctx.project) return Result::failure("NoProject", "this session has no project slot");
        ctx.project->cells_optimization = u.value("optimization", 1);
        ctx.project->cells_threads = u.value("threads", 0);
        if (ctx.cells) ctx.cells->set_performance(ctx.project->cells_threads, ctx.project->cells_optimization);
        return Result::success();
      }});
}

}  // namespace d3
