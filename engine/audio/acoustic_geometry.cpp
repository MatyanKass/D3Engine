// See acoustic_geometry.h.
#include "audio/acoustic_geometry.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>

#include "d3sound/d3sound.h"

#include "cells/cell_sim.h"
#include "scene/scene.h"

namespace d3::audio {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kWindow = 120.0f;       // m from the window's centre that are heard
constexpr float kWindowDrift = 40.0f;   // m the listener may walk before the window follows
constexpr float kMargin = 8.0f;         // m of front and back plane around the level
constexpr float kTiles = 600.0f;        // at most about this many plane tiles
constexpr float kTileMin = 3.0f;        // m
constexpr float kEnclosureReach = 30.0f;  // m: farther walls do not make a place closed
constexpr int kEnclosureRays = 16;
constexpr float kSmallest = 0.3f;       // m: moving things below this are not heard as obstacles
constexpr float kPushMove = 0.03f, kPushTurn = 0.035f;  // m, rad
constexpr float kBlock = 0.25f;         // m, cells are heard in blocks of this size
constexpr double kCellPeriod = 1.0;     // s between looks at the cell world
constexpr double kCellPatience = 8.0;   // s between rebuilds while the cells never rest (falling sand)

// The closing planes, by how open the place is (first five) and by reverb preset.
enum Surface { kOpen, kAiry, kHalf, kClosed, kSealed, kSmallRoom, kHall, kCave, kSurfaces };
constexpr float kSurfaceAbsorption[kSurfaces] = {0.95f, 0.75f, 0.5f, 0.32f, 0.2f, 0.5f, 0.15f, 0.1f};

int surface_of(const std::string& preset) {
  if (preset == "small_room") return kSmallRoom;
  if (preset == "hall") return kHall;
  if (preset == "cave") return kCave;
  return kOpen;  // outdoor, none
}

int surface_of(ReverbPreset p) {
  switch (p) {
    case ReverbPreset::SmallRoom: return kSmallRoom;
    case ReverbPreset::Hall: return kHall;
    case ReverbPreset::Cave: return kCave;
    default: return kOpen;
  }
}

bool finite(float v) { return std::isfinite(v); }

// The nearest entity from `id` up that `has` something; null = none.
template <class F>
const Entity* nearest_up(const Scene& scene, EntityId id, F has) {
  for (std::size_t guard = 0; guard <= kMaxHierarchyDepth && id != kNoEntity; ++guard) {
    const Entity* e = scene.find(id);
    if (!e) return nullptr;
    if (has(*e)) return e;
    id = e->parent;
  }
  return nullptr;
}

bool is_moving(const Scene& scene, EntityId id) {
  return nearest_up(scene, id, [](const Entity& e) { return e.body && e.body->type != BodyType::Static; }) != nullptr;
}

// 2D+ scenes: the layer whose slab is cut by the plane of the game. Walls are often
// sprites there (docs/2dplus-layers.md); layers in front and behind are scenery.
bool wall_layer(const Scene& scene, EntityId listener, int& layer) {
  const auto solid = [](const LayerDef& d) {
    return d.thickness > 0 && (d.shadows == "cast" || d.shadows == "cast_receive");
  };
  const Entity* l = scene.find(listener);
  if (l && l->transform) {
    const auto it = scene.layers.defs.find(l->transform->layer);
    if (it != scene.layers.defs.end() && solid(it->second)) {
      layer = it->first;
      return true;
    }
  }
  float best = 0;
  for (const auto& [index, d] : scene.layers.defs)
    if (solid(d) && d.thickness > best) {
      best = d.thickness;
      layer = index;
    }
  return best > 0;
}

d3s_object object_of(vec2 pos, vec2 half, bool circle, float rot, float half_depth, int material, int group) {
  d3s_object o{};
  o.position = {pos.x, pos.y, 0};
  const float s = std::sin(rot / 2), c = std::cos(rot / 2);
  if (circle) {  // a cylinder whose axis (Y) lies along the depth
    o.shape = D3S_SHAPE_CYLINDER;
    o.rotation = {0.70710678f, 0, 0, 0.70710678f};
    o.size = {2 * half.x, 2 * half_depth, 2 * half.x};
  } else {
    o.shape = D3S_SHAPE_BOX;
    o.rotation = {0, 0, s, c};
    o.size = {2 * half.x, 2 * half.y, 2 * half_depth};
  }
  o.material = material;
  o.group = group;
  return o;
}

struct Mesh {
  std::vector<float> points;
  std::vector<int> materials;  // per triangle

  void triangle(const d3s_vec3& a, const d3s_vec3& b, const d3s_vec3& c, int material) {
    for (const d3s_vec3& p : {a, b, c}) points.insert(points.end(), {p.x, p.y, p.z});
    materials.push_back(material);
  }
  // The side of a shape: from a to b (counter-clockwise outline), all the way through the depth.
  void side(vec2 a, vec2 b, float z, int material) {
    const d3s_vec3 a0{a.x, a.y, -z}, a1{a.x, a.y, z}, b0{b.x, b.y, -z}, b1{b.x, b.y, z};
    triangle(a0, b1, a1, material);
    triangle(a0, b0, b1, material);
  }
  // A piece of the front (facing -Z) and the back plane (facing +Z).
  void planes(float x0, float y0, float x1, float y1, float z, int material) {
    triangle({x0, y0, -z}, {x1, y0, -z}, {x1, y1, -z}, material);
    triangle({x0, y0, -z}, {x1, y1, -z}, {x0, y1, -z}, material);
    triangle({x0, y0, z}, {x1, y1, z}, {x1, y0, z}, material);
    triangle({x0, y0, z}, {x0, y1, z}, {x1, y1, z}, material);
  }
  void give(d3s_scene* scene) const {
    if (materials.empty()) {
      d3s_scene_set_mesh(scene, nullptr);
      return;
    }
    d3s_mesh_desc d{};
    d.positions = points.data();
    d.vertex_count = std::uint32_t(points.size() / 3);
    d.triangle_count = std::uint32_t(materials.size());
    d.materials = materials.data();
    d3s_scene_set_mesh(scene, &d);
  }
};

}  // namespace

AcousticGeometry::AcousticGeometry() : scene_(d3s_scene_create()) {
  const auto add = [&](float absorption, float scattering, float loss_db) {
    d3s_material m{};
    for (int b = 0; b < D3S_BANDS; ++b) {
      m.absorption[b] = absorption;
      m.scattering[b] = scattering;
      m.transmission[b] = loss_db;
    }
    return d3s_scene_add_material(scene_, &m);
  };
  for (const float a : kSurfaceAbsorption) surfaces_.push_back(add(a, 0.5f, 80));
  d3s_material soft{{0.15f, 0.3f, 0.45f, 0.55f, 0.6f, 0.65f, 0.65f}, {}, {30, 34, 38, 44, 50, 55, 60}};
  std::fill(std::begin(soft.scattering), std::end(soft.scattering), 0.6f);
  soft_ = d3s_scene_add_material(scene_, &soft);
}

AcousticGeometry::~AcousticGeometry() { d3s_scene_destroy(scene_); }

int AcousticGeometry::material_of(SoundSurface s) const {
  switch (s) {
    case SoundSurface::Concrete: return D3S_MAT_CONCRETE;
    case SoundSurface::Stone: return D3S_MAT_CONCRETE_RAW;
    case SoundSurface::Brick: return D3S_MAT_BRICK;
    case SoundSurface::Plaster: return D3S_MAT_PLASTER;
    case SoundSurface::Wood: return D3S_MAT_WOOD_SOLID;
    case SoundSurface::Glass: return D3S_MAT_GLASS;
    case SoundSurface::Metal: return D3S_MAT_METAL;
    case SoundSurface::Tile:
    case SoundSurface::Ice: return D3S_MAT_TILE;
    case SoundSurface::Earth:
    case SoundSurface::Sand:
    case SoundSurface::Snow: return soft_;
    case SoundSurface::Carpet: return D3S_MAT_CARPET;
    case SoundSurface::Curtain: return D3S_MAT_CURTAIN_HEAVY;
    case SoundSurface::Foam: return D3S_MAT_ACOUSTIC_FOAM;
    case SoundSurface::Plant: return D3S_MAT_PLANT;
  }
  return D3S_MAT_CONCRETE;
}

// Cell materials by name (D3 Physics' standard set and what mods may add).
int AcousticGeometry::material_of_cell(const std::string& name, bool powder) const {
  static const std::map<std::string, SoundSurface> known{
      {"wall", SoundSurface::Concrete}, {"concrete", SoundSurface::Concrete}, {"stone", SoundSurface::Stone},
      {"brick", SoundSurface::Brick},   {"wood", SoundSurface::Wood},         {"glass", SoundSurface::Glass},
      {"iron", SoundSurface::Metal},    {"steel", SoundSurface::Metal},       {"metal", SoundSurface::Metal},
      {"ice", SoundSurface::Ice},       {"earth", SoundSurface::Earth},       {"snow", SoundSurface::Snow}};
  const auto it = known.find(name);
  return it != known.end() ? material_of(it->second) : powder ? soft_ : int(D3S_MAT_CONCRETE);
}

int AcousticGeometry::group_of(const Scene& scene, EntityId entity) {
  if (entity == kNoEntity) return 0;
  const Entity* body = nearest_up(scene, entity, [](const Entity& e) { return e.body.has_value(); });
  return int((body ? body->id : entity) % 2147483647u) + 1;
}

bool AcousticGeometry::Shape::contains(vec2 p, float margin) const {
  const float dx = p.x - pos.x, dy = p.y - pos.y;
  if (circle) return dx * dx + dy * dy < (half.x + margin) * (half.x + margin);
  const float reach = half.x + half.y + margin;
  if (std::fabs(dx) > reach || std::fabs(dy) > reach) return false;
  const float c = std::cos(rot), s = std::sin(rot);
  return std::fabs(dx * c + dy * s) < half.x + margin && std::fabs(dy * c - dx * s) < half.y + margin;
}

bool AcousticGeometry::in_window(vec2 p, float reach) const {
  return std::fabs(p.x - window_.x) < kWindow + reach && std::fabs(p.y - window_.y) < kWindow + reach;
}

void AcousticGeometry::collect(const Input& in) {
  still_.clear();
  moving_.clear();
  zones_.clear();
  beyond_ = false;
  int layer = 0;
  const bool walls_are_sprites = !in.scene.layers.defs.empty() && wall_layer(in.scene, in.listener_entity, layer);
  for (const auto& [id, e] : in.scene.entities()) {
    if (e.audio_zone) {
      const Transform2D w = in.scene.world_transform(id);
      zones_.push_back({w.pos, {std::fabs(e.audio_zone->half.x * w.scale.x), std::fabs(e.audio_zone->half.y * w.scale.y)},
                        surface_of(e.audio_zone->preset)});
    }
    Shape s;
    const bool collider = e.collider && !e.collider->sensor;
    const bool see_through = e.light_map && std::max({e.light_map->transmit.x, e.light_map->transmit.y,
                                                       e.light_map->transmit.z}) > 0.25f;
    if (!collider) {
      if (!walls_are_sprites || !e.sprite || !e.transform || e.transform->layer != layer) continue;
      if (!e.sprite->image.empty() && e.sprite->image != "builtin:circle") continue;  // its outline is not known
      if (e.sprite->tint.w < 0.5f && !e.light_map) continue;
    }
    const Transform2D w = in.scene.world_transform(id);
    const float sx = std::fabs(w.scale.x), sy = std::fabs(w.scale.y);
    s.entity = id;
    s.pos = w.pos;
    s.circle = collider ? e.collider->shape == ColliderShape::Circle : e.sprite->image == "builtin:circle";
    if (s.circle) {  // the size physics uses
      const float r = (collider ? e.collider->radius : 0.5f * std::max(e.sprite->size.x, e.sprite->size.y)) * std::max(sx, sy);
      s.half = {r, r};
    } else {
      const vec2 half = collider ? e.collider->half : vec2{e.sprite->size.x / 2, e.sprite->size.y / 2};
      s.half = {half.x * sx, half.y * sy};
      s.rot = w.rot;
    }
    if (!finite(s.pos.x) || !finite(s.pos.y) || !finite(s.half.x) || !finite(s.half.y) || !finite(s.rot)) continue;
    if (s.half.x < 1e-3f || s.half.y < 1e-3f) continue;
    const float reach = s.half.x + s.half.y;
    beyond_ = beyond_ || !in_window(s.pos, -reach);
    if (!in_window(s.pos, reach)) continue;
    const bool moves = is_moving(in.scene, id) || restless_.count(id);
    if (moves && 2 * std::max(s.half.x, s.half.y) < kSmallest) continue;
    const Entity* named = nearest_up(in.scene, id, [](const Entity& a) { return a.sound_material.has_value(); });
    const int usual = see_through || e.glass ? D3S_MAT_GLASS : moves ? D3S_MAT_WOOD_SOLID : D3S_MAT_CONCRETE;
    s.material = named ? material_of(named->sound_material->surface) : usual;
    s.group = group_of(in.scene, id);
    (moves ? moving_ : still_).push_back(s);
  }
}

// Solid and powder cells as boxes: the grid is reduced to blocks, equal neighbours merged.
void AcousticGeometry::collect_cells(const ICellSim* cells) {
  if (!cells) {
    cells_beyond_ = false;
    cells_.clear();
    cell_blocks_.clear();
    return;
  }
  if (now_ - last_cells_ < kCellPeriod) return;
  last_cells_ = now_;
  const int w = cells->width(), h = cells->height();
  const float cell = cells->cell_size();
  const std::uint8_t* field = cells->material_field();
  if (!field || w <= 0 || h <= 0 || !(cell > 0)) return;
  const int k = std::max({1, int(std::lround(kBlock / cell)), (std::max(w, h) + 255) / 256});
  std::vector<std::uint8_t> kind(256, 0);  // 0 = air; else material + 1
  const std::vector<CellMaterialInfo> materials = cells->materials();
  for (std::size_t i = 0; i < materials.size() && i < 256; ++i) {
    const CellMaterialInfo& m = materials[i];
    if (m.state == "solid" || m.state == "powder")
      kind[i] = std::uint8_t(1 + material_of_cell(m.name, m.state == "powder"));
  }
  const int bw = (w + k - 1) / k, bh = (h + k - 1) / k;
  std::vector<std::uint8_t> blocks(std::size_t(bw) * std::size_t(bh), 0);
  for (int by = 0; by < bh; ++by)
    for (int bx = 0; bx < bw; ++bx) {
      int solid = 0, all = 0, votes = 0;
      std::uint8_t which = 0;
      for (int y = by * k; y < std::min(h, (by + 1) * k); ++y)
        for (int x = bx * k; x < std::min(w, (bx + 1) * k); ++x, ++all) {
          const std::uint8_t m = kind[field[std::size_t(y) * std::size_t(w) + std::size_t(x)]];
          if (!m) continue;
          ++solid;
          if (votes == 0) which = m;  // the most frequent one (majority vote)
          votes += m == which ? 1 : -1;
        }
      if (2 * solid >= all) blocks[std::size_t(by) * std::size_t(bw) + std::size_t(bx)] = which;
    }
  const vec2 origin = cells->origin();
  if (blocks == cell_blocks_ && bw == blocks_w_ && bh == blocks_h_) {
    cell_wait_ = std::max(kCellPeriod, cell_wait_ / 2);
    return;
  }
  // A dug passage is heard within a second; cells that change all the time, less and less often.
  if (!cell_blocks_.empty()) {
    if (now_ - cells_changed_ < cell_wait_) return;
    cell_wait_ = std::min(kCellPatience, cell_wait_ * 2);
  }
  cells_changed_ = now_;
  cell_blocks_ = blocks;
  blocks_w_ = bw;
  blocks_h_ = bh;
  cells_beyond_ = false;
  cells_.clear();
  const auto at = [&](int x, int y) -> std::uint8_t& { return blocks[std::size_t(y) * std::size_t(bw) + std::size_t(x)]; };
  for (int y = 0; y < bh; ++y)
    for (int x = 0; x < bw; ++x) {
      const std::uint8_t m = at(x, y);
      if (!m) continue;
      int x1 = x + 1, y1 = y + 1;
      while (x1 < bw && at(x1, y) == m) ++x1;
      const auto row = [&](int r) {
        for (int i = x; i < x1; ++i)
          if (at(i, r) != m) return false;
        return true;
      };
      while (y1 < bh && row(y1)) ++y1;
      for (int r = y; r < y1; ++r)
        for (int i = x; i < x1; ++i) at(i, r) = 0;
      const float px = cell * float(k), right = cell * float(std::min(w, x1 * k)), top = cell * float(std::min(h, y1 * k));
      Shape s;
      s.half = {(right - px * float(x)) / 2, (top - px * float(y)) / 2};
      s.pos = {origin.x + px * float(x) + s.half.x, origin.y + px * float(y) + s.half.y};
      s.material = m - 1;
      cells_beyond_ = cells_beyond_ || !in_window(s.pos, -(s.half.x + s.half.y));
      if (in_window(s.pos, s.half.x + s.half.y)) cells_.push_back(s);
    }
}

void AcousticGeometry::build() {
  const std::vector<Shape>& shapes = built_.shapes;
  const float depth = half_depth_ + 0.2f;  // a little through the planes: no gap at the edge
  Mesh mesh;
  vec2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
  for (const Shape& s : shapes) {
    const int n = s.circle ? 16 : 4;
    const float c = std::cos(s.rot), sn = std::sin(s.rot);
    vec2 p[16];
    for (int i = 0; i < n; ++i) {
      if (s.circle) {
        const float a = 2 * kPi * float(i) / 16;
        p[i] = {s.pos.x + s.half.x * std::cos(a), s.pos.y + s.half.x * std::sin(a)};
      } else {
        const float x = (i == 1 || i == 2 ? 1 : -1) * s.half.x, y = (i >= 2 ? 1 : -1) * s.half.y;
        p[i] = {s.pos.x + x * c - y * sn, s.pos.y + x * sn + y * c};
      }
      lo = {std::min(lo.x, p[i].x), std::min(lo.y, p[i].y)};
      hi = {std::max(hi.x, p[i].x), std::max(hi.y, p[i].y)};
    }
    for (int i = 0; i < n; ++i) mesh.side(p[i], p[(i + 1) % n], depth, s.material);
  }
  mesh.give(scene_);
  if (!shapes.empty()) {
    lo = {std::max(lo.x, window_.x - kWindow) - kMargin, std::max(lo.y, window_.y - kWindow) - kMargin};
    hi = {std::min(hi.x, window_.x + kWindow) + kMargin, std::min(hi.y, window_.y + kWindow) + kMargin};
    const float w = hi.x - lo.x, h = hi.y - lo.y, tile = std::max(kTileMin, std::sqrt(w * h / kTiles));
    const int nx = std::max(1, int(std::ceil(w / tile))), ny = std::max(1, int(std::ceil(h / tile)));
    const auto solid = [&](vec2 p) {
      return std::any_of(shapes.begin(), shapes.end(), [&](const Shape& s) { return s.contains(p); });
    };
    // How much of the horizon walls take, from the first free point of the tile.
    const auto by_shape = [&](vec2 c) {
      static constexpr vec2 kTry[5] = {{0, 0}, {-0.33f, -0.33f}, {0.33f, 0.33f}, {-0.33f, 0.33f}, {0.33f, -0.33f}};
      for (const vec2& t : kTry) {
        const vec2 p{c.x + t.x * tile, c.y + t.y * tile};
        if (solid(p)) continue;
        int hits = 0;
        for (int i = 0; i < kEnclosureRays; ++i) {
          const float a = 2 * kPi * (float(i) + 0.5f) / kEnclosureRays;
          d3s_ray_hit hit;
          hits += d3s_scene_raycast(scene_, {p.x, p.y, 0}, {std::cos(a), std::sin(a), 0}, kEnclosureReach, &hit);
        }
        // Bare ground takes half the horizon and is still the open air.
        const float closed = std::clamp((float(hits) / kEnclosureRays - 0.625f) / 0.3125f, 0.0f, 1.0f);
        return int(std::lround(closed * 4));
      }
      return int(kHalf);
    };
    const auto surface = [&](vec2 c) {
      const Zone* best = nullptr;
      for (const Zone& z : built_.zones)
        if (std::fabs(c.x - z.pos.x) <= z.half.x && std::fabs(c.y - z.pos.y) <= z.half.y &&
            (!best || z.half.x * z.half.y < best->half.x * best->half.y))
          best = &z;
      return best ? best->surface : room_ >= 0 ? room_ : by_shape(c);
    };
    for (int y = 0; y < ny; ++y) {
      int from = 0, kind = -1;
      for (int x = 0; x <= nx; ++x) {
        const int s = x < nx ? surface({lo.x + (float(x) + 0.5f) * tile, lo.y + (float(y) + 0.5f) * tile}) : -1;
        if (s == kind) continue;
        if (kind >= 0)
          mesh.planes(lo.x + float(from) * tile, lo.y + float(y) * tile, lo.x + float(x) * tile,
                      lo.y + float(y + 1) * tile, half_depth_, surfaces_[std::size_t(kind)]);
        from = x;
        kind = s;
      }
    }
    mesh.give(scene_);
  }
  stats_.triangles = int(mesh.materials.size());
  ++stats_.rebuilds;
}

bool AcousticGeometry::sync_bodies() {
  bool changed = false;
  for (Body& b : bodies_) b.seen = false;
  std::size_t at = 0;  // both lists are in entity order
  std::vector<Body> added;
  for (const Shape& s : moving_) {
    while (at < bodies_.size() && bodies_[at].shape.entity < s.entity) ++at;
    if (at < bodies_.size() && bodies_[at].shape.entity == s.entity) {
      Body& b = bodies_[at];
      b.seen = true;
      Shape probe = s;
      probe.pos = b.shape.pos;
      probe.rot = b.shape.rot;
      const bool same = probe == b.shape && std::fabs(s.pos.x - b.shape.pos.x) < kPushMove &&
                        std::fabs(s.pos.y - b.shape.pos.y) < kPushMove && std::fabs(s.rot - b.shape.rot) < kPushTurn;
      if (same) continue;
      b.shape = s;
      const d3s_object o = object_of(s.pos, s.half, s.circle, s.rot, half_depth_, s.material, s.group);
      d3s_scene_set_object(scene_, b.object, &o);
      changed = true;
    } else {
      added.push_back({s, -1, true});
    }
  }
  for (const Body& b : bodies_)
    if (!b.seen) {
      d3s_scene_remove_object(scene_, b.object);
      changed = true;
    }
  std::erase_if(bodies_, [](const Body& b) { return !b.seen; });
  if (!added.empty()) {
    for (Body& b : added) {
      const Shape& s = b.shape;
      const d3s_object o = object_of(s.pos, s.half, s.circle, s.rot, half_depth_, s.material, s.group);
      b.object = d3s_scene_add_object(scene_, &o);
    }
    std::erase_if(added, [](const Body& b) { return b.object < 0; });
    bodies_.insert(bodies_.end(), added.begin(), added.end());
    std::sort(bodies_.begin(), bodies_.end(),
              [](const Body& a, const Body& b) { return a.shape.entity < b.shape.entity; });
    changed = true;
  }
  return changed;
}

bool AcousticGeometry::update(const Input& in) {
  now_ += in.dt > 0 && std::isfinite(in.dt) ? in.dt : 0;
  if (!have_window_ || std::fabs(in.listener.x - window_.x) > kWindowDrift ||
      std::fabs(in.listener.y - window_.y) > kWindowDrift) {
    window_ = in.listener;
    have_window_ = true;
    last_cells_ = -1e9;
    cell_blocks_.clear();
  }
  const float half_depth = std::clamp(in.pan_depth, 0.01f, 50.0f) + 1.0f;
  const bool deeper = half_depth != half_depth_;
  half_depth_ = half_depth;
  room_ = in.room == "none" ? -1 : surface_of(in.room);

  collect(in);
  // A "static" shape that is somewhere else now is moved by a script: from here on an object.
  bool again = false;
  std::size_t at = 0;
  for (const Shape& s : still_) {
    while (at < built_.shapes.size() && built_.shapes[at].entity != kNoEntity && built_.shapes[at].entity < s.entity) ++at;
    if (at >= built_.shapes.size() || built_.shapes[at].entity != s.entity) continue;
    const Shape& was = built_.shapes[at];
    if (was.pos.x != s.pos.x || was.pos.y != s.pos.y || was.rot != s.rot) {
      restless_.insert(s.entity);
      again = true;
    }
  }
  if (again) collect(in);
  collect_cells(in.cells);

  bool changed = false;
  Built want{still_, zones_, half_depth_, room_, beyond_ || cells_beyond_ ? window_ : vec2{}};
  want.shapes.insert(want.shapes.end(), cells_.begin(), cells_.end());
  // Building takes time: a level that keeps changing (digging) is rebuilt less often the
  // bigger it is. Counted in simulation time, so a replay hears the same.
  const double gap = 0.2 + 0.0005 * double(want.shapes.size());
  if (!(want == built_) && (stats_.rebuilds == 0 || again || now_ - last_build_ >= gap)) {
    built_ = std::move(want);
    build();
    last_build_ = now_;
    changed = true;
  }
  if (deeper) {
    for (const Body& b : bodies_) d3s_scene_remove_object(scene_, b.object);
    bodies_.clear();
  }
  changed = sync_bodies() || changed;
  stats_.still = int(built_.shapes.size());
  stats_.moving = int(bodies_.size());
  return changed;
}

vec2 AcousticGeometry::emission_point(EntityId entity, vec2 pos, vec2 listener) const {
  if (entity == kNoEntity) return pos;
  const auto it = std::lower_bound(still_.begin(), still_.end(), entity,
                                   [](const Shape& s, EntityId id) { return s.entity < id; });
  if (it == still_.end() || it->entity != entity || !it->contains(pos) || it->contains(listener)) return pos;
  const float dx = listener.x - pos.x, dy = listener.y - pos.y, d = std::sqrt(dx * dx + dy * dy);
  float in = 0, out = 1;  // the shape is convex: one crossing
  for (int i = 0; i < 24; ++i) {
    const float m = (in + out) / 2;
    (it->contains({pos.x + dx * m, pos.y + dy * m}) ? in : out) = m;
  }
  const float t = std::min(1.0f, out + 0.05f / std::max(d, 1e-3f));
  return {pos.x + dx * t, pos.y + dy * t};
}

vec2 AcousticGeometry::free_point(vec2 p) const {
  for (int step = 0; step < 8; ++step) {
    const Shape* inside = nullptr;
    for (const Shape& s : built_.shapes)
      if (s.contains(p, 0.02f)) {
        inside = &s;
        break;
      }
    if (!inside) break;
    const Shape& s = *inside;
    const float dx = p.x - s.pos.x, dy = p.y - s.pos.y;
    if (s.circle) {
      const float d = std::sqrt(dx * dx + dy * dy), r = s.half.x + 0.05f;
      p = d > 1e-4f ? vec2{s.pos.x + dx * r / d, s.pos.y + dy * r / d} : vec2{s.pos.x, s.pos.y + r};
      continue;
    }
    const float c = std::cos(s.rot), sn = std::sin(s.rot);
    float x = dx * c + dy * sn, y = dy * c - dx * sn;
    if (s.half.x - std::fabs(x) < s.half.y - std::fabs(y)) x = std::copysign(s.half.x + 0.05f, x);
    else y = std::copysign(s.half.y + 0.05f, y);
    p = {s.pos.x + x * c - y * sn, s.pos.y + x * sn + y * c};
  }
  return p;
}

}  // namespace d3::audio
