// TypeScript declarations and Markdown reference from the registry. See api_docs.h.
#include "script/api_docs.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/registry.h"
#include "script/script_common.h"

namespace d3 {

using nlohmann::json;

namespace {

// ---- helpers ------------------------------------------------------------------

std::string pascal(const std::string& s) {
  std::string out;
  bool up = true;
  for (char c : s) {
    if (c == '.' || c == '_' || c == '-') {
      up = true;
      continue;
    }
    out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
    up = false;
  }
  return out;
}

bool is_ident(const std::string& s) {
  if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0]))) return false;
  return std::all_of(s.begin(), s.end(),
                     [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; });
}

std::string doc_text(const std::string& s) {  // safe inside /** */ and one line
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '/') {
      out += "*\\/";
      ++i;
    } else if (s[i] == '\n') {
      out += ' ';
    } else {
      out += s[i];
    }
  }
  return out;
}

std::string md_cell(const std::string& s) {  // safe inside a Markdown table cell
  std::string out;
  for (char c : s) {
    if (c == '|') out += "\\|";
    else if (c == '\n') out += ' ';
    else out += c;
  }
  return out;
}

std::string num(const json& v) {
  if (v.is_number_integer()) return std::to_string(v.get<std::int64_t>());
  if (v.is_number_unsigned()) return std::to_string(v.get<std::uint64_t>());
  std::string s = v.dump();
  return s;
}

std::vector<std::string> types_of(const json& schema) {
  std::vector<std::string> out;
  if (!schema.contains("type")) return out;
  const json& t = schema["type"];
  if (t.is_string()) out.push_back(t.get<std::string>());
  else if (t.is_array())
    for (const auto& x : t) out.push_back(x.get<std::string>());
  return out;
}

const std::set<std::string>& script_ceiling() { return script_effects_ceiling(); }

// "yes" | "policy" | "no" for a command called from a script.
std::string script_access(const CommandDesc& c, std::string* why) {
  if (c.name.rfind("project.", 0) == 0) {
    if (why) *why = "project.* would replace the running world (NotAllowedFromScript)";
    return "no";
  }
  bool policy = false;
  for (const std::string& e : c.effects) {
    if (!script_ceiling().count(e)) {
      if (why) *why = "needs effect '" + e + "', which scripts can never have (EffectDenied)";
      return "no";
    }
    if (!default_script_effects().count(e)) {
      policy = true;
      if (why) *why = "needs effect '" + e + "': grant it in .d3/policy.json \"script_effects\"";
    }
  }
  return policy ? "policy" : "yes";
}

// Known error codes per group (from the built-in commands; a command of a new group
// lists only the generic ones until it is added here).
const std::map<std::string, std::vector<std::string>>& group_errors() {
  static const std::map<std::string, std::vector<std::string>> m{
      {"journal", {"NoJournal", "NothingToUndo", "NothingToRedo", "NotUndoable", "Conflict"}},
      {"layer", {"NotFound", "InvalidScene", "NoProject", "IoError", "PathOutsideProject"}},
      {"light2p", {"NoProject", "IoError", "PathOutsideProject"}},
      {"logs", {}},
      {"physics", {"NoPhysics", "NotFound"}},
      {"physics3d", {"NoPhysics", "NotFound", "InvalidParams", "LimitReached", "ReadOnly", "Unsupported"}},
      {"playtest", {"NoProject", "NotAvailable", "SimulationError", "IoError", "PathOutsideProject"}},
      {"project", {"NoProject", "NoProjectRoot", "AlreadyExists", "IoError", "PathOutsideProject", "ProjectLoadError",
                   "SceneLoadError", "SyncFailed"}},
      {"render", {"NoProject", "RenderError", "IoError", "PathOutsideProject"}},
      {"scene", {"NoScene", "NotFound", "AlreadyExists", "ParentNotFound", "ParentCycle", "Conflict"}},
  };
  return m;
}

// ---- TypeScript ---------------------------------------------------------------

std::string jsdoc_of(const json& s) {
  std::vector<std::string> parts;
  if (s.contains("description")) {
    std::string d = doc_text(s["description"].get<std::string>());
    if (!d.empty() && d.back() != '.') d += '.';
    parts.push_back(d);
  }
  if (s.contains("x-units")) parts.push_back("Units: " + doc_text(s["x-units"].get<std::string>()) + ".");
  const json* range = &s;
  if (s.contains("items") && s["items"].is_object()) range = &s["items"];
  if (range->contains("minimum") || range->contains("maximum")) {
    std::string r = "Range: ";
    r += range->contains("minimum") ? num((*range)["minimum"]) : "-inf";
    r += " .. ";
    r += range->contains("maximum") ? num((*range)["maximum"]) : "inf";
    parts.push_back(r + ".");
  }
  const std::vector<std::string> ts = types_of(s);
  if (std::find(ts.begin(), ts.end(), std::string("integer")) != ts.end()) parts.push_back("Integer.");
  if (s.contains("default")) parts.push_back("Default: " + doc_text(s["default"].dump()) + ".");
  std::string out;
  for (const auto& p : parts) out += (out.empty() ? "" : " ") + p;
  return out;
}

std::string ts_type(const json& s, int indent);

std::string ts_object(const json& s, int indent) {
  const std::string pad(static_cast<std::size_t>(indent + 2), ' ');
  const bool has_props = s.contains("properties") && s["properties"].is_object() && !s["properties"].empty();
  if (!has_props) {
    if (s.contains("additionalProperties") && s["additionalProperties"].is_object())
      return "Record<string, " + ts_type(s["additionalProperties"], indent) + ">";
    return "Record<string, unknown>";
  }
  std::set<std::string> required;
  if (s.contains("required"))
    for (const auto& r : s["required"]) required.insert(r.get<std::string>());
  std::string out = "{\n";
  for (const auto& [k, v] : s["properties"].items()) {
    const std::string d = jsdoc_of(v);
    if (!d.empty()) out += pad + "/** " + d + " */\n";
    out += pad + (is_ident(k) ? k : json(k).dump()) + (required.count(k) ? "" : "?") + ": " + ts_type(v, indent + 2) +
           ";\n";
  }
  out += std::string(static_cast<std::size_t>(indent), ' ') + "}";
  return out;
}

std::string ts_type(const json& s, int indent) {
  if (!s.is_object()) return "unknown";
  if (s.contains("enum")) {
    std::string out;
    for (const auto& e : s["enum"]) out += (out.empty() ? "" : " | ") + e.dump();
    return out.empty() ? "never" : out;
  }
  std::vector<std::string> alts;
  for (const std::string& t : types_of(s)) {
    if (t == "object") alts.push_back(ts_object(s, indent));
    else if (t == "array") {
      const std::string item = s.contains("items") ? ts_type(s["items"], indent) : "unknown";
      const bool fixed = s.contains("minItems") && s.contains("maxItems") && s["minItems"] == s["maxItems"] &&
                         s["minItems"].get<int>() >= 1 && s["minItems"].get<int>() <= 4;
      if (fixed) {
        std::string tup = "[";
        for (int i = 0; i < s["minItems"].get<int>(); ++i) tup += (i ? ", " : "") + item;
        alts.push_back(tup + "]");
      } else {
        const bool simple = item.find_first_of(" |{&") == std::string::npos;
        alts.push_back(simple ? item + "[]" : "Array<" + item + ">");
      }
    } else if (t == "number" || t == "integer") alts.push_back("number");
    else if (t == "string") alts.push_back("string");
    else if (t == "boolean") alts.push_back("boolean");
    else if (t == "null") alts.push_back("null");
  }
  if (alts.empty()) return s.contains("properties") ? ts_object(s, indent) : "unknown";
  std::string out;
  for (const auto& a : alts) out += (out.empty() ? "" : " | ") + a;
  return out;
}

// Results are made by the engine: a field the schema lists is there unless it says
// otherwise, so result types mark every listed field as present.
json all_required(const json& s) {
  if (!s.is_object()) return s;
  json out = s;
  if (out.contains("properties") && out["properties"].is_object()) {
    if (!out.contains("required")) {
      out["required"] = json::array();
      for (const auto& [k, v] : out["properties"].items()) out["required"].push_back(k);
    }
    for (auto& [k, v] : out["properties"].items()) v = all_required(v);
  }
  if (out.contains("items")) out["items"] = all_required(out["items"]);
  return out;
}

bool params_optional(const json& params) { return !params.contains("required") || params["required"].empty(); }

std::string event_tuple(const ScriptEventDesc& d) {
  std::string out = "[";
  for (std::size_t i = 0; i < d.args.size(); ++i) {
    const ScriptEventArg& a = d.args[i];
    std::string t = a.type == "integer" ? "number" : a.type == "object" ? "any" : a.type;
    out += (i ? ", " : "") + a.name + ": " + t;
  }
  return out + "]";
}

std::string event_jsdoc(const ScriptEventDesc& d, const std::string& pad) {
  std::string out = pad + "/**\n" + pad + " * " + doc_text(d.doc) + "\n";
  for (const ScriptEventArg& a : d.args) {
    out += pad + " * @param " + a.name + " " + doc_text(a.doc);
    if (!a.units.empty()) out += " (" + a.units + ")";
    out += "\n";
  }
  return out + pad + " */\n";
}

}  // namespace

std::string generate_dts(const Registry& reg) {
  std::ostringstream o;
  o << "// Kinex " << kKinexVersion
    << " script API for JavaScript and TypeScript. Generated by `kinex --dump-dts` from the\n"
       "// command registry and the script event bus: do not edit. Guide: docs/scripting.md;\n"
       "// reference: docs/api/. Units: meters, seconds, kilograms, radians; X right, Y up.\n"
       "// Scripts run as JavaScript (ES2023, QuickJS-ng). Compile TypeScript outside the engine\n"
       "// (tsc or esbuild) to .js / .mjs next to the sources; this file types the globals.\n\n";
  o << "/** A connection returned by `connect`/`once`. */\n"
       "interface KinexConnection {\n  /** False after `disconnect()` (or after a `once` handler ran). */\n"
       "  readonly connected: boolean;\n  /** Stops calling the handler. */\n  disconnect(): void;\n}\n\n"
       "/** An event: handlers run in connection order; an error in one is reported and the others still run. */\n"
       "interface KinexSignal<A extends unknown[]> {\n"
       "  connect(handler: (...args: A) => void | Promise<void>): KinexConnection;\n"
       "  /** Like connect, but the handler runs only the first time. */\n"
       "  once(handler: (...args: A) => void | Promise<void>): KinexConnection;\n}\n\n"
       "/** What a failed command throws: message \"Code: text\", `code` the stable error code. */\n"
       "interface KinexCommandError extends Error {\n  /** \"NotFound\", \"InvalidParams\", \"EffectDenied\", ... */\n"
       "  code: string;\n}\n\n";

  const auto cmds = reg.list();
  for (const CommandDesc* c : cmds) {
    const std::string base = pascal(c->name);
    o << "/** Parameters of `" << c->name << "`. */\n";
    o << "type " << base << "Params = " << ts_type(c->params_schema, 0) << ";\n";
    o << "/** Result of `" << c->name << "`. */\n";
    // Parts of a result the registry does not describe are `any`, not `unknown`: scripts read
    // them directly (r.entity.name) and the reference page says what is there.
    std::string result = ts_type(all_required(c->result_schema), 0);
    for (std::size_t at = result.find("unknown"); at != std::string::npos; at = result.find("unknown", at))
      result.replace(at, 7, "any");
    o << "type " << base << "Result = " << result << ";\n\n";
  }
  o << "/** Every command: name -> parameter and result types (for `kinex.call`). */\n"
       "interface KinexCommands {\n";
  for (const CommandDesc* c : cmds) {
    const std::string base = pascal(c->name);
    o << "  " << json(c->name).dump() << ": { params: " << base << "Params; result: " << base << "Result };\n";
  }
  o << "}\n\n";

  o << "/** The engine API: every command of the registry, and the global events. */\n"
       "declare namespace kinex {\n"
       "  /**\n   * Runs any command by name. Throws a KinexCommandError when the command fails.\n"
       "   * @example kinex.call(\"scene.get\", { id: 3 })\n   */\n"
       "  function call<N extends keyof KinexCommands>(name: N, params?: KinexCommands[N][\"params\"]): "
       "KinexCommands[N][\"result\"];\n"
       "  /** All command names, sorted. */\n  function commands(): string[];\n";
  for (const ScriptEventDesc& d : script_events()) {
    if (d.scope != ScriptEventDesc::Scope::Global) continue;
    o << event_jsdoc(d, "  ") << "  const " << d.name << ": KinexSignal<" << event_tuple(d) << ">;\n";
  }
  std::string group;
  for (const CommandDesc* c : cmds) {
    const auto dot = c->name.find('.');
    if (dot == std::string::npos) continue;
    const std::string g = c->name.substr(0, dot), action = c->name.substr(dot + 1);
    if (g == "call" || g == "commands" || find_script_event(g)) continue;
    if (g != group) {
      if (!group.empty()) o << "  };\n";
      o << "  /** `" << g << ".*` commands (docs/api/" << g << ".md). */\n  const " << g << ": {\n";
      group = g;
    }
    std::string why;
    const std::string access = script_access(*c, &why);
    o << "    /**\n     * " << doc_text(c->doc) << "\n";
    o << "     *\n     * Effects: " << (c->effects.empty() ? std::string("none (read-only)") : "") ;
    for (std::size_t i = 0; i < c->effects.size(); ++i) o << (i ? ", " : "") << c->effects[i];
    o << ". Undoable: " << (c->undoable ? "yes" : "no") << ".\n";
    if (access == "policy") o << "     * From scripts: " << doc_text(why) << ".\n";
    if (access == "no") o << "     * @deprecated Not callable from scripts: " << doc_text(why) << ".\n";
    o << "     * @throws {KinexCommandError} see docs/api/" << g << ".md\n     */\n";
    const std::string base = pascal(c->name);
    o << "    " << (is_ident(action) ? action : json(action).dump()) << "(params"
      << (params_optional(c->params_schema) ? "?" : "") << ": " << base << "Params): " << base << "Result;\n";
  }
  if (!group.empty()) o << "  };\n";
  o << "}\n\n";

  o << "/** The script's own entity, and the events delivered only to it. */\n"
       "declare const script: {\n  /** Id of the entity this script belongs to. */\n  readonly Id: number;\n"
       "  /** Name of that entity when the script loaded. */\n  readonly Name: string;\n"
       "  /** Project-relative path of the script file. */\n  readonly File: string;\n";
  for (const ScriptEventDesc& d : script_events()) {
    if (d.scope != ScriptEventDesc::Scope::Entity) continue;
    o << event_jsdoc(d, "  ") << "  readonly " << d.name << ": KinexSignal<" << event_tuple(d) << ">;\n";
  }
  o << "};\n\n";
  o << "/** Writes to the engine log (tab-separated, like Luau's print). Never stdout. */\n"
       "declare function print(...args: unknown[]): void;\n"
       "/** Engine log: log/info/debug = info, warn = warning, error = error. */\n"
       "interface Console {\n  log(...args: any[]): void;\n  info(...args: any[]): void;\n"
       "  debug(...args: any[]): void;\n  warn(...args: any[]): void;\n  error(...args: any[]): void;\n}\n"
       "declare var console: Console;\n"
       "/** `now()` is simulation time in ms (the same clock as Date.now()), never the wall clock. */\n"
       "interface Performance {\n  now(): number;\n}\n"
       "declare var performance: Performance;\n"
       "/** CommonJS require of a project file: \"./x\" relative to this file, else relative to the project folder. */\n"
       "declare function require(path: string): any;\n"
       "declare var module: { exports: any; readonly id: string };\n"
       "declare var exports: any;\n";
  return o.str();
}

// ---- Markdown -------------------------------------------------------------------

namespace {

std::string md_type(const json& s) {
  if (s.contains("enum")) {
    std::string out;
    for (const auto& e : s["enum"]) out += (out.empty() ? "" : " \\| ") + std::string("`") + e.dump() + "`";
    return out;
  }
  std::string out;
  for (const std::string& t : types_of(s)) {
    std::string one = t;
    if (t == "array") {
      std::string item = "any";
      if (s.contains("items") && s["items"].is_object()) {
        const auto it = types_of(s["items"]);
        item = it.empty() ? "any" : it.front();
        if (item == "array") item = "array";
      }
      if (s.contains("minItems") && s.contains("maxItems") && s["minItems"] == s["maxItems"])
        one = item + "[" + num(s["minItems"]) + "]";
      else
        one = item + "[]";
    }
    out += (out.empty() ? "" : " or ") + one;
  }
  return out.empty() ? "any" : out;
}

std::string md_range(const json& s) {
  const json* r = &s;
  if (s.contains("items") && s["items"].is_object()) r = &s["items"];
  std::string out;
  if (r->contains("minimum") || r->contains("maximum"))
    out = (r->contains("minimum") ? num((*r)["minimum"]) : std::string("-inf")) + " .. " +
          (r->contains("maximum") ? num((*r)["maximum"]) : std::string("inf"));
  if (s.contains("minLength") || s.contains("maxLength"))
    out += (out.empty() ? "" : "; ") + std::string("length ") +
           (s.contains("minLength") ? num(s["minLength"]) : "0") + " .. " +
           (s.contains("maxLength") ? num(s["maxLength"]) : "inf");
  if (s.contains("maxItems") && !(s.contains("minItems") && s["minItems"] == s["maxItems"]))
    out += (out.empty() ? "" : "; ") + std::string("at most ") + num(s["maxItems"]) + " items";
  return out;
}

void md_rows(const json& s, const std::string& prefix, bool parent_required, std::ostringstream& o, int depth) {
  if (!s.is_object() || !s.contains("properties") || depth > 6) return;
  std::set<std::string> required;
  if (s.contains("required"))
    for (const auto& r : s["required"]) required.insert(r.get<std::string>());
  for (const auto& [k, v] : s["properties"].items()) {
    const std::string path = prefix.empty() ? k : prefix + "." + k;
    const bool req = parent_required && required.count(k) > 0;
    o << "| `" << md_cell(path) << "` | " << md_type(v) << " | "
      << (v.contains("x-units") ? md_cell(v["x-units"].get<std::string>()) : "") << " | " << md_cell(md_range(v))
      << " | " << (v.contains("default") ? "`" + md_cell(v["default"].dump()) + "`" : "") << " | "
      << (req ? "yes" : "") << " | "
      << (v.contains("description") ? md_cell(v["description"].get<std::string>()) : "") << " |\n";
    md_rows(v, path, req, o, depth + 1);
  }
}

// A plausible example value for a schema (required fields, plus up to two simple optional ones).
json example_of(const json& s, int depth) {
  if (!s.is_object() || depth > 4) return nullptr;
  if (s.contains("default")) return s["default"];
  if (s.contains("enum") && !s["enum"].empty()) return s["enum"][0];
  const auto ts = types_of(s);
  const std::string t = ts.empty() ? (s.contains("properties") ? "object" : "") : ts.front();
  if (t == "integer") {
    if (s.contains("minimum")) return std::max<std::int64_t>(s["minimum"].get<std::int64_t>(), 1);
    return 1;
  }
  if (t == "number") {
    double v = 1.0;
    if (s.contains("minimum") && s["minimum"].get<double>() > v) v = s["minimum"].get<double>();
    if (s.contains("maximum") && s["maximum"].get<double>() < v) v = s["maximum"].get<double>();
    return v;
  }
  if (t == "boolean") return true;
  if (t == "string") return "Crate";
  if (t == "array") {
    json a = json::array();
    const int n = s.contains("minItems") ? std::min(s["minItems"].get<int>(), 4) : 0;
    for (int i = 0; i < n; ++i) a.push_back(example_of(s.contains("items") ? s["items"] : json::object(), depth + 1));
    return a;
  }
  if (t == "object") {
    json o = json::object();
    std::set<std::string> required;
    if (s.contains("required"))
      for (const auto& r : s["required"]) required.insert(r.get<std::string>());
    int optional = 0;
    if (s.contains("properties")) {
      for (const auto& [k, v] : s["properties"].items()) {
        const auto vt = types_of(v);
        const bool simple = !vt.empty() && vt.front() != "object" &&
                            (vt.front() != "array" || (v.contains("minItems") && v["minItems"].get<int>() > 0));
        if (required.count(k) || (simple && optional < 2 && depth == 0)) {
          if (!required.count(k)) ++optional;
          o[k] = example_of(v, depth + 1);
        }
      }
    }
    return o;
  }
  return nullptr;
}

std::string js_value(const json& v) {
  if (v.is_object()) {
    if (v.empty()) return "{}";
    std::string out = "{ ";
    bool first = true;
    for (const auto& [k, x] : v.items()) {
      out += (first ? "" : ", ") + (is_ident(k) ? k : json(k).dump()) + ": " + js_value(x);
      first = false;
    }
    return out + " }";
  }
  if (v.is_array()) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + js_value(v[i]);
    return out + "]";
  }
  return v.is_null() ? "null" : v.dump();
}

std::string luau_value(const json& v) {
  if (v.is_object()) {
    if (v.empty()) return "{}";
    std::string out = "{ ";
    bool first = true;
    for (const auto& [k, x] : v.items()) {
      out += (first ? "" : ", ") + (is_ident(k) ? k : "[" + json(k).dump() + "]") + " = " + luau_value(x);
      first = false;
    }
    return out + " }";
  }
  if (v.is_array()) {
    std::string out = "{ ";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + luau_value(v[i]);
    return v.empty() ? "{}" : out + " }";
  }
  return v.is_null() ? "nil" : v.dump();
}

std::string group_page(const std::string& g, const std::vector<const CommandDesc*>& cmds) {
  std::ostringstream o;
  o << "# `" << g << "` commands\n\n"
    << "Generated by `kinex --dump-docs docs/api` from the command registry: do not edit. Every command is\n"
       "callable from JavaScript (`kinex." << g << ".<name>(params)` or `kinex.call(\"" << g
    << ".<name>\", params)`), Luau (same names, `{ key = value }` tables), MCP (tool `" << g
    << "_<name>`) and the editor. Units: meters, seconds, kilograms, radians.\n\n";
  for (const CommandDesc* c : cmds) o << "- [`" << c->name << "`](#" << g << c->name.substr(g.size() + 1) << ")\n";
  o << "\n";
  for (const CommandDesc* c : cmds) {
    const std::string action = c->name.substr(g.size() + 1);
    o << "<a id=\"" << g << action << "\"></a>\n\n## `" << c->name << "`\n\n" << c->doc << "\n\n";
    std::string why;
    const std::string access = script_access(*c, &why);
    o << "- Effects: ";
    if (c->effects.empty()) o << "none (read-only)";
    for (std::size_t i = 0; i < c->effects.size(); ++i) o << (i ? ", " : "") << "`" << c->effects[i] << "`";
    o << "\n- Undoable: " << (c->undoable ? "yes (`journal.undo`)" : "no") << "\n";
    o << "- From scripts: "
      << (access == "yes" ? std::string("yes") : access == "policy" ? "only if the project allows it: " + why : "no, " + why)
      << "\n\n";
    o << "### Parameters\n\n";
    if (!c->params_schema.contains("properties") || c->params_schema["properties"].empty()) {
      o << "None (pass `{}` or nothing).\n\n";
    } else {
      o << "| Name | Type | Units | Range | Default | Required | Description |\n|---|---|---|---|---|---|---|\n";
      md_rows(c->params_schema, "", true, o, 0);
      o << "\n";
    }
    o << "### Result\n\n";
    if (!c->result_schema.contains("properties") || c->result_schema["properties"].empty()) {
      o << "An object" << (c->result_schema.contains("description")
                               ? ": " + c->result_schema["description"].get<std::string>()
                               : std::string(" (fields not described)"))
        << ".\n\n";
    } else {
      o << "| Name | Type | Units | Range | Default | Required | Description |\n|---|---|---|---|---|---|---|\n";
      md_rows(c->result_schema, "", false, o, 0);
      o << "\n";
    }
    o << "### Errors\n\n";
    o << "- `InvalidParams`: the parameters do not match the schema (the message names the exact field).\n";
    const auto ge = group_errors().find(g);
    if (ge != group_errors().end())
      for (const std::string& e : ge->second) o << "- `" << e << "`\n";
    if (access == "policy" || (!c->effects.empty() && access != "no"))
      o << "- `EffectDenied` (scripts): the project's `.d3/policy.json` does not grant the effect.\n";
    if (access == "no")
      o << "- `" << (c->name.rfind("project.", 0) == 0 ? "NotAllowedFromScript" : "EffectDenied")
        << "` when called from a script.\n";
    o << "\nThe codes listed per group are the ones its commands use; the error text explains the case.\n\n";
    const json ex = example_of(c->params_schema, 0);
    o << "### Example\n\n```js\n// JavaScript\nconst r = kinex." << g << "." << action << "(" << js_value(ex)
      << ");\n```\n\n```lua\n-- Luau\nlocal r = kinex." << g << "." << action << "(" << luau_value(ex)
      << ")\n```\n\n";
  }
  return o.str();
}

std::string events_page() {
  std::ostringstream o;
  o << "# Script events\n\n"
       "Generated by `kinex --dump-docs docs/api` from the script event bus: do not edit. Both languages get\n"
       "every event. Global events are `kinex.<Name>` in every script; entity events are `script.<Name>` and\n"
       "reach only the scripts of that entity. Handlers run in entity id order across both VMs, in connection\n"
       "order within a script; an error in a handler is reported and the other handlers still run.\n\n";
  for (const ScriptEventDesc& d : script_events()) {
    const bool global = d.scope == ScriptEventDesc::Scope::Global;
    const std::string where = global ? "kinex." : "script.";
    o << "## `" << d.name << "`\n\n" << d.doc << "\n\n- Scope: "
      << (global ? "global (`kinex." + d.name + "`)" : "entity (`script." + d.name + "`)") << "\n\n";
    if (!d.args.empty()) {
      o << "| Argument | Type | Units | Description |\n|---|---|---|---|\n";
      for (const ScriptEventArg& a : d.args)
        o << "| `" << a.name << "` | " << a.type << " | " << a.units << " | " << md_cell(a.doc) << " |\n";
      o << "\n";
    }
    std::string js_args, lua_args;
    for (std::size_t i = 0; i < d.args.size(); ++i) {
      js_args += (i ? ", " : "") + d.args[i].name;
      lua_args += (i ? ", " : "") + d.args[i].name;
    }
    o << "```js\n// JavaScript\nconst c = " << where << d.name << ".connect((" << js_args << ") => {\n  print(\""
      << d.name << "\"" << (js_args.empty() ? "" : ", " + js_args) << ");\n});\n// later: c.disconnect();\n```\n\n"
      << "```lua\n-- Luau\nlocal c = " << where << d.name << ":Connect(function(" << lua_args << ")\n  print(\""
      << d.name << "\"" << (lua_args.empty() ? "" : ", " + lua_args) << ")\nend)\n-- later: c.Disconnect()\n```\n\n";
  }
  return o.str();
}

}  // namespace

std::map<std::string, std::string> generate_api_docs(const Registry& reg) {
  std::map<std::string, std::vector<const CommandDesc*>> groups;
  for (const CommandDesc* c : reg.list()) {
    const auto dot = c->name.find('.');
    groups[dot == std::string::npos ? c->name : c->name.substr(0, dot)].push_back(c);
  }
  std::map<std::string, std::string> files;
  std::ostringstream idx;
  idx << "# Kinex API reference\n\n"
         "Generated by `kinex --dump-docs docs/api` (Kinex "
      << kKinexVersion
      << ") from the command registry and the script event bus: do not edit; a test fails when it is\n"
         "out of date. The guide is [`docs/scripting.md`](../scripting.md); TypeScript/JavaScript types are\n"
         "[`kinex.d.ts`](../../kinex.d.ts) (`kinex --dump-dts`).\n\n"
         "| Group | Commands |\n|---|---|\n";
  for (const auto& [g, cmds] : groups) {
    std::string names;
    for (const CommandDesc* c : cmds) names += (names.empty() ? "" : ", ") + std::string("`") + c->name.substr(g.size() + 1) + "`";
    idx << "| [`" << g << "`](" << g << ".md) | " << names << " |\n";
    files[g + ".md"] = group_page(g, cmds);
  }
  idx << "\nEvents: [events.md](events.md) (";
  bool first = true;
  for (const ScriptEventDesc& d : script_events()) {
    idx << (first ? "" : ", ") << "`" << d.name << "`";
    first = false;
  }
  idx << ").\n\n"
         "\"From scripts\" on each command: *yes* = allowed by default (effects `scene.write`, `physics.write` or\n"
         "none); *only if the project allows it* = add the effect to `.d3/policy.json` `{\"script_effects\": [...]}`\n"
         "(only `journal.write` can be added); *no* = never (`project.*`, file, process and simulation-control\n"
         "effects).\n";
  files["index.md"] = idx.str();
  files["events.md"] = events_page();
  return files;
}

}  // namespace d3
