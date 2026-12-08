// Kinex (D3 Engine) — confine user-supplied paths to a root folder (project
// sandbox for file commands, MCP and scripts).
#pragma once

#include <filesystem>
#include <string>

namespace d3 {

// Resolves `user_path` relative to `root` and checks that the result stays
// inside `root`. The same rules on every OS (projects move between Windows and
// Android): absolute / drive-qualified / UNC / rooted paths, any '\\', any ':'
// (drive letters, alternate data streams) and Windows device names (NUL, CON,
// COM1...) are rejected outright. ".." is folded lexically first ("a/../b" is
// "b"; a path that still starts with ".." is rejected), then every existing
// prefix of the folded path must resolve (symlinks, junctions) inside `root`. An empty root is an error (there is no unconfined mode).
// Rejects NUL bytes.
bool resolve_inside(const std::filesystem::path& root, const std::string& user_path,
                    std::filesystem::path& out, std::string& error);

// Where project templates live: <folder of the running executable>/templates if
// it exists (installed layout), else the source tree's templates/ this binary
// was built from, else empty (project.create then uses the built-in scene).
std::filesystem::path default_templates_root();

}  // namespace d3
