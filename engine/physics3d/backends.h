// Kinex (D3 Engine) — the list of 3D physics backends, by name; the same idea as
// physics2d/backends.h. The engine core knows only this list. Backends built with Kinex
// register in register_builtin_physics3d_backends() (builtin_backends.h, library d3physics3d):
// "d3physics" when KINEX_WITH_D3PHYSICS is on. Without a backend a build has no 3D physics:
// 3D components are kept in the scene but nothing moves them.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "physics3d/physics3d.h"

namespace d3 {

// Used when a project does not name one ("physics3d_backend" in kinex.project.json).
inline constexpr const char* kDefaultPhysics3DBackend = "d3physics";

struct Physics3DBackendInfo {
  std::string name;  // [a-z0-9_-]+
  std::string description;
  std::function<std::unique_ptr<IPhysics3D>()> create;
};

// False (and logged) on an invalid or duplicate name or a missing factory.
bool register_physics3d_backend(Physics3DBackendInfo info);
// Every available backend, sorted by name. Empty = this build has no 3D physics.
std::vector<Physics3DBackendInfo> physics3d_backends();
// Empty name = kDefaultPhysics3DBackend. nullptr and a message with the known names otherwise.
std::unique_ptr<IPhysics3D> make_physics3d(const std::string& name, std::string& error);

}  // namespace d3
