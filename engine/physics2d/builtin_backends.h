// Kinex (D3 Engine) — registers the physics backends built into this Kinex build
// (library d3physics2d). Idempotent and thread-safe: call it from anything that
// may need a physics world (kinex main, Sim::attach, tests) before make_physics().
#pragma once

namespace d3 {

void register_builtin_physics_backends();

}  // namespace d3
