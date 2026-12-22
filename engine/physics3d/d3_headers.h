// D3 Physics' 3D headers, usable next to Kinex' own. Both projects live in namespace d3 and
// both have vec2/vec3/vec4 (core/vec.h here, d3/core/math.h there) with different members, so
// theirs get another name in this translation unit. No function of D3 Physics' 3D interface
// takes or returns one of them (it uses dim3::Vec3), so nothing that is linked changes its name.
#pragma once

// Standard headers first: the renaming below must not reach into them.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define vec2 d3core_vec2
#define vec3 d3core_vec3
#define vec4 d3core_vec4
#include "d3/physics/d3/character.h"
#include "d3/physics/d3/simulation.h"
#include "d3/physics/d3/vehicle.h"
#undef vec2
#undef vec3
#undef vec4
