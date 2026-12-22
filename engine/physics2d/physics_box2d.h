// Kinex (D3 Engine) — Box2D v3 backend of IPhysics2D (single-threaded, 4 sub-steps).
#pragma once

#include <memory>

#include "physics2d/physics2d.h"

namespace d3 {

std::unique_ptr<IPhysics2D> make_physics_box2d();

}  // namespace d3
