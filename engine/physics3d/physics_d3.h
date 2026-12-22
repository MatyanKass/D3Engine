// Kinex (D3 Engine) — IPhysics3D on D3 Physics (d3::phys::dim3::Simulation). Internal to the
// library d3physics3d; everybody else asks physics3d/backends.h for "d3physics".
#pragma once

#include <memory>

#include "physics3d/physics3d.h"

namespace d3 {

std::unique_ptr<IPhysics3D> make_physics3d_d3();

}  // namespace d3
