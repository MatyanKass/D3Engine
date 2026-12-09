// Kinex (D3 Engine) — D3 Physics backend of IPhysics2D (MatyanKass/D3Physics; deterministic, supports clone()).
#pragma once

#include <memory>

#include "physics2d/physics2d.h"

namespace d3 {

std::unique_ptr<IPhysics2D> make_physics_d3();

}  // namespace d3
