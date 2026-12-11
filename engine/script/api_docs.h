// Kinex (D3 Engine) — documentation generated from the command registry and the
// script event bus (script_common.h): the TypeScript declarations of the script
// API (`kinex --dump-dts > kinex.d.ts`) and the API reference, one Markdown page
// per command group plus events and an index (`kinex --dump-docs docs/api`).
//
// Output is deterministic (sorted, no dates): tests compare it with the checked-in
// kinex.d.ts, templates/2d-empty/kinex.d.ts and docs/api/, so a command or event
// change that is not regenerated fails the build's tests.
#pragma once

#include <map>
#include <string>

namespace d3 {

class Registry;

// The whole kinex.d.ts text (LF line ends).
std::string generate_dts(const Registry& reg);
// File name ("index.md", "events.md", "scene.md", ...) -> Markdown text (LF line ends).
std::map<std::string, std::string> generate_api_docs(const Registry& reg);

}  // namespace d3
