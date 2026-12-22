// Kinex (D3 Engine) — the `guide` meta tool: the agent skills and MCP doc
// shipped inside the binary (embedded at build time from skills/*/SKILL.md and
// docs/mcp.md), plus a "commands" topic generated from the registry, so the
// help always matches the engine version.
#pragma once

#include <string>
#include <vector>

namespace d3 {
class Registry;
}

namespace d3::mcp {

struct EmbeddedGuide {
  const char* topic;
  const char* text;
  unsigned long size;
};
// Defined in the generated kinex_guides_embedded.cpp.
const std::vector<EmbeddedGuide>& embedded_guides();

struct GuideTopic {
  std::string name, description, text;
};

// Embedded topics + "commands". Sorted by name except "basics" first.
std::vector<GuideTopic> guide_topics(const Registry& reg);

// Markdown reference of every command (name, doc, effects, parameters).
std::string commands_markdown(const Registry& reg);

}  // namespace d3::mcp
