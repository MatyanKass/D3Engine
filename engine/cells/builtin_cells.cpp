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

json probe_json(const CellProbe& p, int x, int y) {
  json j{{"cell", {x, y}}, {"inside", p.inside}};
  if (!p.inside) return j;
  j["material"] = p.name;
  j["temperature_k"] = float_json(p.temperature_k);
  j["pressure_atm"] = float_json(p.pressure_atm);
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
                                      {"reactions", s.reactions}}},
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

  add(reg, "cells.read", "What is in a cell (by cell or world point): material, temperature (K), gas pressure (atm).",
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
      "phase changes + burning + reaction rules) and set ticks per physics step (0 = paused). Edits the "
      "CellWorld2D component through scene.set: saved with the scene, undoable.",
      object({{"movement", json{{"type", "boolean"}}},
              {"levels", json{{"type", "boolean"}}},
              {"pressure", json{{"type", "boolean"}}},
              {"heat", json{{"type", "boolean"}}},
              {"electricity", json{{"type", "boolean"}}},
              {"reactions", json{{"type", "boolean"}}},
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
}

}  // namespace d3
