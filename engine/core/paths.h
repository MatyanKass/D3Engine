// Kinex (D3 Engine) — confine user-supplied paths to a root folder (project
// sandbox for file commands, MCP and scripts).
#pragma once

#include <filesystem>
#include <string>

namespace d3 {

// Resolves `user_path` relative to `root` and checks that the result stays
// inside `root` after normalization ("..", symlinks of existing parts).
// With a non-empty root, absolute / drive-qualified / UNC / rooted paths, ':'
// (alternate data streams) and Windows device names (NUL, CON, COM1...) are
// rejected outright. Empty root = no confinement (path made absolute).
// Rejects NUL bytes.
bool resolve_inside(const std::filesystem::path& root, const std::string& user_path,
                    std::filesystem::path& out, std::string& error);

}  // namespace d3
