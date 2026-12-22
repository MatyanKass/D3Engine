// Kinex (D3 Engine) — plain-text description of the world for agents and
// humans: what is where (meters), sizes, colliders, bodies, who touches whom.
#pragma once

#include <optional>
#include <string>

#include "core/ids.h"
#include "core/vec.h"
#include "scene/scene.h"

namespace d3 {

struct Region2 {
  vec2 min, max;  // world AABB, m
};

struct Aabb2 {
  vec2 min, max;
};

// World-space bounds: collider if any, else sprite, else the position point.
Aabb2 entity_bounds(const Scene& scene, EntityId id);

// only: describe one entity (and its contacts); region: entities whose bounds
// overlap the region. Both empty = whole scene.
std::string describe_scene(const Scene& scene, std::optional<EntityId> only = std::nullopt,
                           std::optional<Region2> region = std::nullopt);

}  // namespace d3
