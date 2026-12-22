// Kinex (D3 Engine) — stable ids shared by scene, journal and tools.
#pragma once

#include <cstdint>

namespace d3 {

// Stable entity id, unique within a scene, never reused, persisted in files.
using EntityId = std::uint64_t;
// 0 means "no entity" (e.g. the parent of a root entity).
inline constexpr EntityId kNoEntity = 0;

}  // namespace d3
