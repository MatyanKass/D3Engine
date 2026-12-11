// Kinex (D3 Engine) — the list of 2D physics backends. Everything in the engine
// that needs a physics world (Sim, predict, tests) asks this list by name instead
// of naming a backend: adding D3 Physics is one register call plus one line in
// the project file ("physics_backend": "d3physics"), no change in the runtime.
//
// The list itself lives in the engine core and knows no backend. Backends built
// with Kinex register in register_builtin_physics_backends() (builtin_backends.h,
// library d3physics2d): "box2d" today, "d3physics" when KINEX_WITH_D3PHYSICS is on.
// Anything else may call register_physics_backend() at startup.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "physics2d/physics2d.h"

namespace d3 {

// Used when a project does not name a backend: D3 Physics when this build has it
// (it passed the switch criteria of docs/physics-backend.md on 2026-12-11), else Box2D.
inline constexpr const char* kPreferredPhysicsBackend = "d3physics";
inline constexpr const char* kFallbackPhysicsBackend = "box2d";
// kPreferredPhysicsBackend if registered, else kFallbackPhysicsBackend.
std::string default_physics_backend();

struct PhysicsBackendInfo {
  std::string name;         // [a-z0-9_-]+, as written in kinex.project.json
  std::string description;  // one line for `physics.backends` and the inspector
  std::function<std::unique_ptr<IPhysics2D>()> create;
};

// False (and logged) on an empty/invalid/duplicate name or a missing factory.
bool register_physics_backend(PhysicsBackendInfo info);

// Every available backend, sorted by name (built-ins included).
std::vector<PhysicsBackendInfo> physics_backends();

// A new world of the named backend; empty name = default_physics_backend().
// nullptr and a message listing the known names if there is no such backend.
std::unique_ptr<IPhysics2D> make_physics(const std::string& name, std::string& error);

}  // namespace d3
