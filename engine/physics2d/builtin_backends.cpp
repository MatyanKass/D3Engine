#include "physics2d/builtin_backends.h"

#include <mutex>

#include "physics2d/backends.h"

#if defined(KINEX_HAS_BOX2D)
#include "physics2d/physics_box2d.h"
#endif
#if defined(KINEX_HAS_D3PHYSICS)
#include "cells/cell_sim_d3.h"
#include "physics2d/physics_d3.h"  // written together with D3 Physics plan step 1.18
#endif

namespace d3 {

void register_builtin_physics_backends() {
  static std::once_flag once;
  std::call_once(once, [] {
#if defined(KINEX_HAS_BOX2D)
    register_physics_backend(PhysicsBackendInfo{
        "box2d", "Box2D v3.1.1 (MIT): rigid bodies and colliders, 4 sub-steps, one thread",
        [] { return make_physics_box2d(); }});
#endif
#if defined(KINEX_HAS_D3PHYSICS)
    register_physics_backend(PhysicsBackendInfo{"d3physics", "D3 Physics (MatyanKass/D3Physics)",
                                                [] { return make_physics_d3(); }});
    register_cell_sim_d3();  // CellWorld2D runs on D3 Physics
#endif
  });
}

}  // namespace d3
