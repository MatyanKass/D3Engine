#include "scene/describe.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <vector>

#include "core/detmath.h"

namespace d3 {

namespace {

constexpr float kTouchGap = 0.01f;     // m
constexpr std::size_t kMaxListed = 500;
constexpr std::size_t kMaxContactBodies = 2000;

bool overlaps(const Aabb2& a, const Aabb2& b, float gap) {
  return a.min.x <= b.max.x + gap && b.min.x <= a.max.x + gap && a.min.y <= b.max.y + gap &&
         b.min.y <= a.max.y + gap;
}

std::string fmt_vec(vec2 v) { return std::format("({:.2f}, {:.2f})", v.x, v.y); }

const char* body_name(BodyType t) {
  switch (t) {
    case BodyType::Static: return "static";
    case BodyType::Dynamic: return "dynamic";
    case BodyType::Kinematic: return "kinematic";
  }
  return "?";
}

const char* light_name(Light2D::Kind k) {
  switch (k) {
    case Light2D::Point: return "point";
    case Light2D::Beam: return "beam";
    case Light2D::Spot: return "spot";
    case Light2D::Sun: return "sun";
  }
  return "?";
}

std::string label(const Entity& e) { return std::format("{} [{}]", e.name, e.id); }

std::string describe_entity(const Scene& scene, const Entity& e) {
  const Transform2D w = scene.world_transform(e.id);
  std::vector<std::string> parts;
  if (e.parent != kNoEntity)
    if (const Entity* p = scene.find(e.parent)) parts.push_back("child of " + label(*p));
  if (w.rot != 0.0f) parts.push_back(std::format("rot {:.2f} rad", w.rot));
  if (w.scale.x != 1.0f || w.scale.y != 1.0f) parts.push_back("scale " + fmt_vec(w.scale));
  if (w.layer != 0) parts.push_back(std::format("layer {}", w.layer));
  if (e.collider) {
    const Collider2D& c = *e.collider;
    if (c.shape == ColliderShape::Box)
      parts.push_back(std::format("collider box {:.2f} x {:.2f} m", 2.0f * c.half.x * std::fabs(w.scale.x),
                                  2.0f * c.half.y * std::fabs(w.scale.y)));
    else
      parts.push_back(std::format("collider circle radius {:.2f} m",
                                  c.radius * std::max(std::fabs(w.scale.x), std::fabs(w.scale.y))));
    parts.back() += std::format(" (friction {:.2f}, restitution {:.2f}{})", c.friction, c.restitution,
                                c.sensor ? ", sensor" : "");
  }
  if (e.body) {
    if (e.body->type == BodyType::Dynamic)
      parts.push_back(std::format("dynamic body {:.2f} kg", e.body->mass));
    else
      parts.push_back(std::format("{} body", body_name(e.body->type)));
  }
  if (e.sprite)
    parts.push_back(std::format("sprite \"{}\" {:.2f} x {:.2f} m", e.sprite->image, e.sprite->size.x * w.scale.x,
                                e.sprite->size.y * w.scale.y));
  if (e.camera)
    parts.push_back(std::format("camera zoom {:.2f}, shows {:.2f} m vertically", e.camera->zoom,
                                e.camera->view_height / (e.camera->zoom > 0 ? e.camera->zoom : 1.0f)));
  if (e.light)
    parts.push_back(std::format("light {} power {:.2f}, {:.0f} K{}", light_name(e.light->kind), e.light->power,
                                e.light->temperature_k, e.light->spectral ? ", spectral" : ""));
  if (e.glass)
    parts.push_back(std::format("glass ior {:.2f}, abbe {:.1f}{}", e.glass->ior_d, e.glass->abbe,
                                e.glass->polygon.empty() ? ", collider shape"
                                                         : std::format(", {}-point outline", e.glass->polygon.size())));
  if (e.mirror)
    parts.push_back(e.mirror->curvature == 0.0f ? std::string("mirror flat")
                                                 : std::format("mirror curvature {:.3f} 1/m", e.mirror->curvature));
  if (e.script) parts.push_back(std::format("script \"{}\"", e.script->file));
  if (e.cells)
    parts.push_back(std::format("cell world {} x {} cells of {:.3f} m ({:.2f} x {:.2f} m from here up and right)",
                                e.cells->width, e.cells->height, e.cells->cell_size,
                                float(e.cells->width) * e.cells->cell_size, float(e.cells->height) * e.cells->cell_size));
  if (!e.tags.empty()) {
    std::string t = "tags";
    for (const auto& tag : e.tags) t += " " + tag;
    parts.push_back(t);
  }
  std::string line = std::format("[{}] {} at {} m", e.id, e.name, fmt_vec(w.pos));
  for (const auto& p : parts) line += "; " + p;
  return line;
}

bool is_static(const Entity& e) { return !e.body || e.body->type == BodyType::Static; }

}  // namespace

Aabb2 entity_bounds(const Scene& scene, EntityId id) {
  const Entity* e = scene.find(id);
  const Transform2D w = scene.world_transform(id);
  vec2 ext{0.0f, 0.0f};
  if (e && e->collider) {
    const float sx = std::fabs(w.scale.x), sy = std::fabs(w.scale.y);
    if (e->collider->shape == ColliderShape::Circle) {
      const float r = e->collider->radius * std::max(sx, sy);
      ext = {r, r};
    } else {
      const float hx = e->collider->half.x * sx, hy = e->collider->half.y * sy;
      // detmath, not std::sin/cos: scene.query(region) is callable from scripts.
      const float c = std::fabs(static_cast<float>(detmath::cos(w.rot)));
      const float s = std::fabs(static_cast<float>(detmath::sin(w.rot)));
      ext = {c * hx + s * hy, s * hx + c * hy};
    }
  } else if (e && e->sprite) {
    ext = {0.5f * std::fabs(e->sprite->size.x * w.scale.x), 0.5f * std::fabs(e->sprite->size.y * w.scale.y)};
  }
  return Aabb2{{w.pos.x - ext.x, w.pos.y - ext.y}, {w.pos.x + ext.x, w.pos.y + ext.y}};
}

std::string describe_scene(const Scene& scene, std::optional<EntityId> only, std::optional<Region2> region) {
  std::vector<const Entity*> shown;
  for (const auto& [id, e] : scene.entities()) {
    if (only && id != *only) continue;
    if (region && !overlaps(entity_bounds(scene, id), Aabb2{region->min, region->max}, 0.0f)) continue;
    shown.push_back(&e);
  }

  std::string out = std::format("Scene \"{}\": {} entities", scene.name, scene.size());
  if (only || region) out += std::format(", {} shown", shown.size());
  if (region) out += std::format(" in region {} .. {} m", fmt_vec(region->min), fmt_vec(region->max));
  out += ". Units: meters, kilograms, seconds, radians; X right, Y up; layer = draw order.\n";
  for (std::size_t i = 0; i < shown.size() && i < kMaxListed; ++i) out += describe_entity(scene, *shown[i]) + "\n";
  if (shown.size() > kMaxListed)
    out += std::format("... and {} more (narrow with a region or scene.query)\n", shown.size() - kMaxListed);

  // Contacts: shown colliders against all colliders (bounds touching within kTouchGap).
  std::vector<const Entity*> colliders;
  for (const auto& [id, e] : scene.entities())
    if (e.collider && colliders.size() < kMaxContactBodies) colliders.push_back(&e);
  std::vector<std::string> contacts;
  for (const Entity* a : shown) {
    if (!a->collider) continue;
    const Aabb2 ba = entity_bounds(scene, a->id);
    for (const Entity* b : colliders) {
      if (b->id == a->id) continue;
      // Each pair once: if both are shown, only from the lower id.
      const bool b_shown = std::find(shown.begin(), shown.end(), b) != shown.end();
      if (b_shown && b->id < a->id) continue;
      if (!overlaps(ba, entity_bounds(scene, b->id), kTouchGap)) continue;
      // Moving body first: "Crate touches Floor".
      const Entity* first = a;
      const Entity* second = b;
      if (is_static(*a) && !is_static(*b)) std::swap(first, second);
      contacts.push_back(std::format("- {} touches {}", label(*first), label(*second)));
    }
  }
  if (!contacts.empty()) {
    out += std::format("Contacts (bounds within {:.2f} m):\n", kTouchGap);
    for (const auto& c : contacts) out += c + "\n";
  } else if (!colliders.empty()) {
    out += "Contacts: none.\n";
  }
  return out;
}

}  // namespace d3
