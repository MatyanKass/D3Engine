#include "mcp/guide.h"

#include <algorithm>

#include "commands/registry.h"

namespace d3::mcp {

namespace {

// "description: ..." from a YAML frontmatter block ("---" ... "---").
std::string frontmatter_description(const std::string& text) {
  if (!text.starts_with("---")) return {};
  const auto end = text.find("\n---", 3);
  const std::string head = text.substr(0, end == std::string::npos ? 0 : end);
  const auto pos = head.find("\ndescription:");
  if (pos == std::string::npos) return {};
  auto start = pos + 13;
  auto eol = head.find('\n', start);
  std::string d = head.substr(start, eol == std::string::npos ? std::string::npos : eol - start);
  while (!d.empty() && (d.front() == ' ' || d.front() == '"')) d.erase(d.begin());
  while (!d.empty() && (d.back() == ' ' || d.back() == '"' || d.back() == '\r')) d.pop_back();
  return d;
}

void param_lines(const nlohmann::json& schema, std::string& out) {
  if (!schema.is_object() || !schema.contains("properties")) return;
  std::vector<std::string> required;
  if (schema.contains("required") && schema["required"].is_array())
    for (const auto& r : schema["required"]) required.push_back(r.get<std::string>());
  for (const auto& [k, v] : schema["properties"].items()) {
    out += "  - `" + k + "`";
    if (v.contains("type")) out += " (" + (v["type"].is_string() ? v["type"].get<std::string>() : v["type"].dump()) + ")";
    else if (v.contains("enum")) out += " (one of " + v["enum"].dump() + ")";
    if (std::find(required.begin(), required.end(), k) != required.end()) out += " required";
    if (v.contains("x-units")) out += " [" + v["x-units"].get<std::string>() + "]";
    if (v.contains("description")) out += ": " + v["description"].get<std::string>();
    out += "\n";
  }
}

}  // namespace

std::string commands_markdown(const Registry& reg) {
  std::string out =
      "# Kinex commands\n\nEvery engine action is one of these commands. Over MCP a command `group.action` is the "
      "tool `group_action` (scene.describe/query, journal.why/undo/redo are the short tools describe, query, why, "
      "undo, redo). If tools/list shows one tool per group instead (builds with many commands), call the tool "
      "`group` with {\"action\": \"<action>\", \"params\": {...}}. Units: meters, seconds, kilograms, radians; X right, Y up.\n\n";
  for (const CommandDesc* d : reg.list()) {
    out += "## " + d->name + "\n" + d->doc + "\n";
    if (d->effects.empty()) {
      out += "Read-only.\n";
    } else {
      out += "Effects:";
      for (const auto& e : d->effects) out += " " + e;
      out += d->undoable ? " (undoable)\n" : "\n";
    }
    param_lines(d->params_schema, out);
    out += "\n";
  }
  return out;
}

std::vector<GuideTopic> guide_topics(const Registry& reg) {
  std::vector<GuideTopic> out;
  for (const auto& g : embedded_guides()) {
    GuideTopic t;
    t.name = g.topic;
    t.text.assign(g.text, g.size);
    t.description = frontmatter_description(t.text);
    if (t.description.empty()) t.description = "Kinex " + t.name;
    out.push_back(std::move(t));
  }
  out.push_back(GuideTopic{"commands", "Reference of every engine command, generated from the registry.",
                           commands_markdown(reg)});
  std::sort(out.begin(), out.end(), [](const GuideTopic& a, const GuideTopic& b) {
    if ((a.name == "basics") != (b.name == "basics")) return a.name == "basics";
    return a.name < b.name;
  });
  return out;
}

}  // namespace d3::mcp
