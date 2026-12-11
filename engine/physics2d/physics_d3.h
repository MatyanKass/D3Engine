// Kinex (D3 Engine) — D3 Physics backend of IPhysics2D (MatyanKass/D3Physics; deterministic, supports clone()).
#pragma once

#include <cstdint>
#include <memory>

#include "physics2d/physics2d.h"

namespace d3::phys::d2 {
class World;
}

namespace d3 {

std::unique_ptr<IPhysics2D> make_physics_d3();

// The D3 Physics world behind a "d3physics" backend; nullptr for any other backend.
// *generation changes whenever that world is made again from scratch (build()): bodies
// that someone else added to it (the cell world's terrain) are gone then.
phys::d2::World* d3_world_of(IPhysics2D* physics, std::uint64_t* generation = nullptr);

}  // namespace d3
