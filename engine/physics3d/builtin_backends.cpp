#include "physics3d/builtin_backends.h"

#include <mutex>

#include "physics3d/backends.h"

#if defined(KINEX_HAS_D3PHYSICS)
#include "physics3d/physics_d3.h"
#endif

namespace d3 {

void register_builtin_physics3d_backends() {
  static std::once_flag once;
  std::call_once(once, [] {
#if defined(KINEX_HAS_D3PHYSICS)
    register_physics3d_backend(Physics3DBackendInfo{
        "d3physics", "D3 Physics 3D (MatyanKass/D3Physics): bodies, vehicles, characters, destruction, water, cloth, fire",
        [] { return make_physics3d_d3(); }});
#endif
  });
}

}  // namespace d3
