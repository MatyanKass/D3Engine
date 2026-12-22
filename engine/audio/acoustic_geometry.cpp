// See acoustic_geometry.h.
#include "audio/acoustic_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <map>
#include <utility>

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
constexpr std::uint8_t kLying = 0x40, kStanding = 0x80;  // beside a material + 1: a thin wall goes through
static_assert(D3S_MAT_BUILTIN_COUNT + 16 < kLying);
constexpr int kCellsPerStep = 1 << 17;  // looked at in one step
constexpr double kPatienceMost = 60.0;  // s, for shapes that move again and again
constexpr std::size_t kCrowd = 16;      // more new shapes than this at once are a level, not bullets
constexpr double kZoneRest = 0.5, kZonePatience = 8.0;  // s
constexpr float kSunk = 0.3f;           // m into the level from which a sound is lifted out
constexpr float kGap = 0.05f;           // m kept from the surface then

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

EntityId AcousticGeometry::owner_of(const Scene& scene, EntityId entity) {
  const Entity* e = nearest_up(scene, entity, [](const Entity& a) { return a.collider && !a.collider->sensor; });
  return e ? e->id : entity;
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
  zones_now_.clear();
  found_.clear();
  found_track_.clear();
  tracks_before_.swap(tracks_);
  tracks_.clear();
  std::size_t before = 0, fresh = 0;
  beyond_ = false;
  int layer = 0;
  const bool walls_are_sprites = !in.scene.layers.defs.empty() && wall_layer(in.scene, in.listener_entity, layer);
  for (const auto& [id, e] : in.scene.entities()) {
    if (e.audio_zone) {
      const Transform2D w = in.scene.world_transform(id);
      zones_now_.push_back({w.pos, {std::fabs(e.audio_zone->half.x * w.scale.x), std::fabs(e.audio_zone->half.y * w.scale.y)},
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
    const bool moves = is_moving(in.scene, id);
    if (!moves) {
      while (before < tracks_before_.size() && tracks_before_[before].entity < id) ++before;
      Track t;
      if (before < tracks_before_.size() && tracks_before_[before].entity == id) {
        t = tracks_before_[before];
        if (t.pos.x != s.pos.x || t.pos.y != s.pos.y || t.half.x != s.half.x || t.half.y != s.half.y || t.rot != s.rot) {
          if (!t.loose) t.patience = std::min(kPatienceMost, t.patience * 2);
          t.loose = true;
          t.moved = now_;
        } else if (t.loose && now_ - t.moved >= t.patience) {
          t.loose = false;
        }
      } else {  // spawned: a bullet or a wall, time will tell
        t.entity = id;
        t.loose = stats_.rebuilds > 0;
        t.moved = now_;
        ++fresh;
      }
      t.pos = s.pos;
      t.half = s.half;
      t.rot = s.rot;
      tracks_.push_back(t);
    }
    const float reach = s.half.x + s.half.y;
    beyond_ = beyond_ || !in_window(s.pos, -reach);
    if (!in_window(s.pos, reach)) continue;
    const Entity* named = nearest_up(in.scene, id, [](const Entity& a) { return a.sound_material.has_value(); });
    const int usual = see_through || e.glass ? D3S_MAT_GLASS : moves ? D3S_MAT_WOOD_SOLID : D3S_MAT_CONCRETE;
    s.material = named ? material_of(named->sound_material->surface) : usual;
    s.group = group_of(in.scene, id);
    found_.push_back(s);
    found_track_.push_back(moves ? std::size_t(-1) : tracks_.size() - 1);
  }
  const bool crowd = fresh > kCrowd;
  for (std::size_t i = 0; i < found_.size(); ++i) {
    const Shape& s = found_[i];
    bool loose = true;
    if (found_track_[i] != std::size_t(-1)) {
      Track& t = tracks_[found_track_[i]];
      if (crowd && t.loose && t.moved == now_ && t.patience == 1) t.loose = false;  // patience 1: never moved
      loose = t.loose;
    }
    if (!loose) still_.push_back(s);
    else if (2 * std::max(s.half.x, s.half.y) >= kSmallest) moving_.push_back(s);
  }
}

// A zone on something that moves would have the level rebuilt every step.
void AcousticGeometry::settle_zones() {
  if (zones_now_ != zones_before_) {
    zone_moved_ = now_;
    zones_before_ = zones_now_;
  }
  if (zones_now_ == zones_) return;
  bool only_moved = zones_now_.size() == zones_.size();
  for (std::size_t i = 0; only_moved && i < zones_.size(); ++i) only_moved = zones_[i].surface == zones_now_[i].surface;
  if (only_moved && now_ - zone_moved_ < kZoneRest && now_ - zone_followed_ < kZonePatience) return;
  zones_ = zones_now_;
  zone_followed_ = now_;
}

// Solid and powder cells, reduced to blocks.
void AcousticGeometry::collect_cells(const ICellSim* cells) {
  if (!cells) {
    cells_beyond_ = false;
    cells_.clear();
    cell_blocks_.clear();
    scan_.row = -1;
    return;
  }
  const int w = cells->width(), h = cells->height();
  const float cell = cells->cell_size();
  const std::uint8_t* field = cells->material_field();
  if (!field || w <= 0 || h <= 0 || !(cell > 0)) return;
  Scan& s = scan_;
  if (s.row >= 0 && (s.w != w || s.h != h)) s.row = -1;
  if (s.row < 0) {
    if (now_ - last_cells_ < kCellPeriod) return;
    last_cells_ = now_;
    s.w = w;
    s.h = h;
    s.block = std::max({1, int(std::lround(kBlock / cell)), (std::max(w, h) + 255) / 256});
    s.row = 0;
    s.kind.assign(256, 0);  // 0 = air; else material + 1
    const std::vector<CellMaterialInfo> materials = cells->materials();
    for (std::size_t i = 0; i < materials.size() && i < 256; ++i) {
      const CellMaterialInfo& m = materials[i];
      if (m.state == "solid" || m.state == "powder")
        s.kind[i] = std::uint8_t(1 + material_of_cell(m.name, m.state == "powder"));
    }
  }
  const int k = s.block, bw = (w + k - 1) / k, bh = (h + k - 1) / k;
  if (s.row == 0) {
    s.blocks.assign(std::size_t(bw) * std::size_t(bh), 0);
    s.thin.assign(s.blocks.size(), 0);
  }
  // The first look is a whole one: the level has to be there before its first sound.
  const int rows = cell_blocks_.empty() ? bh : std::max(1, kCellsPerStep / (w * k));
  for (const int end = std::min(bh, s.row + rows); s.row < end; ++s.row)
    for (int bx = 0; bx < bw; ++bx) {
      const int x0 = bx * k, x1 = std::min(w, x0 + k), y0 = s.row * k, y1 = std::min(h, y0 + k);
      int solid = 0, votes = 0;
      std::uint8_t which = 0;
      bool lying = false;     // a row of solid cells from side to side
      std::uint64_t gaps = 0;  // columns that are not solid from top to bottom
      for (int y = y0; y < y1; ++y) {
        const std::uint8_t* row = field + std::size_t(y) * std::size_t(w);
        int in_row = 0;
        for (int x = x0; x < x1; ++x) {
          const std::uint8_t m = s.kind[row[x]];
          if (!m) {
            gaps |= std::uint64_t(1) << ((x - x0) & 63);
            continue;
          }
          ++in_row;
          if (votes == 0) which = m;  // the most frequent one (majority vote)
          votes += m == which ? 1 : -1;
        }
        solid += in_row;
        lying = lying || in_row == x1 - x0;
      }
      const std::size_t at = std::size_t(s.row) * std::size_t(bw) + std::size_t(bx);
      const int across = std::min(64, x1 - x0);
      const bool standing = gaps != (across == 64 ? ~std::uint64_t(0) : (std::uint64_t(1) << across) - 1);
      if (2 * solid >= (x1 - x0) * (y1 - y0)) s.blocks[at] = which;
      else if (lying || standing) s.thin[at] = std::uint8_t(which | (lying ? kLying : 0) | (standing ? kStanding : 0));
    }
  if (s.row < bh) return;
  s.row = -1;
  // A wall thinner than half a block is a wall; the ragged edge of a thick one is not a second.
  const std::vector<std::uint8_t> thick = s.blocks;
  const auto free = [&](int x, int y) {
    return x < 0 || y < 0 || x >= bw || y >= bh || !thick[std::size_t(y) * std::size_t(bw) + std::size_t(x)];
  };
  for (int y = 0; y < bh; ++y)
    for (int x = 0; x < bw; ++x) {
      const std::size_t at = std::size_t(y) * std::size_t(bw) + std::size_t(x);
      const std::uint8_t t = s.thin[at];
      if (t && (((t & kLying) && free(x, y - 1) && free(x, y + 1)) ||
                ((t & kStanding) && free(x - 1, y) && free(x + 1, y))))
        s.blocks[at] = t & (kLying - 1);
    }
  const vec2 origin = cells->origin();
  if (s.blocks == cell_blocks_ && bw == blocks_w_ && bh == blocks_h_ && cell == cell_size_ &&
      origin.x == cells_origin_.x && origin.y == cells_origin_.y) {
    cell_wait_ = std::max(kCellPeriod, cell_wait_ / 2);
    return;
  }
  // A dug passage is heard within a second; cells that change all the time, less and less often.
  if (!cell_blocks_.empty()) {
    if (now_ - cells_changed_ < cell_wait_) return;
    cell_wait_ = std::min(kCellPatience, cell_wait_ * 2);
  }
  cells_changed_ = now_;
  cell_blocks_ = s.blocks;
  blocks_w_ = bw;
  blocks_h_ = bh;
  block_ = k;
  cell_size_ = cell;
  cells_origin_ = origin;
  merge_cells(*cells);
}

// The blocks as boxes: equal neighbours merged.
void AcousticGeometry::merge_cells(const ICellSim& cells) {
  const int w = cells.width(), h = cells.height(), bw = blocks_w_, bh = blocks_h_, k = block_;
  const float cell = cell_size_;
  const vec2 origin = cells_origin_;
  std::vector<std::uint8_t> blocks = cell_blocks_;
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

// Boxes side by side become one: rows first, then rows on top of each other.
void AcousticGeometry::join_shapes() {
  struct Rect {
    std::int64_t x0, y0, x1, y1;  // mm
    int material;
  };
  constexpr float kTurn = kPi / 2, kFar = 1e6f;
  std::vector<Rect> boxes;
  solids_.clear();
  for (const Shape& s : built_.shapes) {
    const float turns = std::round(s.rot / kTurn);
    if (s.circle || std::fabs(s.rot) > 1e4f || std::fabs(s.rot - turns * kTurn) > 1e-4f || std::fabs(s.pos.x) > kFar ||
        std::fabs(s.pos.y) > kFar || std::max(s.half.x, s.half.y) > kFar || std::min(s.half.x, s.half.y) < 0.002f) {
      solids_.push_back(s);
      continue;
    }
    const vec2 half = std::llabs(std::llround(turns)) % 2 ? vec2{s.half.y, s.half.x} : s.half;
    const auto mm = [](double v) { return std::int64_t(std::llround(v * 1000)); };
    boxes.push_back({mm(double(s.pos.x) - half.x), mm(double(s.pos.y) - half.y), mm(double(s.pos.x) + half.x),
                     mm(double(s.pos.y) + half.y), s.material});
  }
  for (const bool rows : {true, false}) {
    const auto across = [&](const Rect& r) { return rows ? std::pair(r.y0, r.y1) : std::pair(r.x0, r.x1); };
    std::sort(boxes.begin(), boxes.end(), [&](const Rect& a, const Rect& b) {
      if (a.material != b.material) return a.material < b.material;
      if (across(a) != across(b)) return across(a) < across(b);
      return rows ? std::pair(a.x0, a.x1) < std::pair(b.x0, b.x1) : std::pair(a.y0, a.y1) < std::pair(b.y0, b.y1);
    });
    std::vector<Rect> joined;
    for (const Rect& r : boxes) {
      if (!joined.empty() && joined.back().material == r.material && across(joined.back()) == across(r)) {
        Rect& last = joined.back();
        std::int64_t& end = rows ? last.x1 : last.y1;
        if ((rows ? r.x0 : r.y0) <= end + 1) {
          end = std::max(end, rows ? r.x1 : r.y1);
          continue;
        }
      }
      joined.push_back(r);
    }
    boxes = std::move(joined);
  }
  for (const Rect& r : boxes) {
    Shape s;
    s.half = {float(double(r.x1 - r.x0) / 2000), float(double(r.y1 - r.y0) / 2000)};
    s.pos = {float(double(r.x0 + r.x1) / 2000), float(double(r.y0 + r.y1) / 2000)};
    s.material = r.material;
    solids_.push_back(s);
  }
}

void AcousticGeometry::build() {
  join_shapes();
  const std::vector<Shape>& shapes = solids_;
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
  // A level that a script scrolls has no still shapes, but it is a place all the same.
  for (const Body& b : bodies_) {
    const Shape& s = b.shape;
    const float reach = std::sqrt(s.half.x * s.half.x + s.half.y * s.half.y);
    if (reach < 1 || !b.level) continue;
    lo = {std::min(lo.x, s.pos.x - reach), std::min(lo.y, s.pos.y - reach)};
    hi = {std::max(hi.x, s.pos.x + reach), std::max(hi.y, s.pos.y + reach)};
  }
  mesh.give(scene_);
  if (lo.x < hi.x) {
    lo = {std::max(lo.x, window_.x - kWindow) - kMargin, std::max(lo.y, window_.y - kWindow) - kMargin};
    hi = {std::min(hi.x, window_.x + kWindow) + kMargin, std::min(hi.y, window_.y + kWindow) + kMargin};
    const float w = hi.x - lo.x, h = hi.y - lo.y, tile = std::max(kTileMin, std::sqrt(w * h / kTiles));
    const int nx = std::max(1, int(std::ceil(w / tile))), ny = std::max(1, int(std::ceil(h / tile)));
    std::vector<std::vector<const Shape*>> near(std::size_t(nx) * std::size_t(ny));  // shapes by tile
    for (const Shape& s : shapes) {
      const float c = std::fabs(std::cos(s.rot)), sn = std::fabs(std::sin(s.rot));
      const vec2 r = s.circle ? s.half : vec2{s.half.x * c + s.half.y * sn, s.half.x * sn + s.half.y * c};
      const auto tile_of = [&](float v, float from, int n) { return int(std::clamp((v - from) / tile, 0.0f, float(n - 1))); };
      for (int y = tile_of(s.pos.y - r.y, lo.y, ny); y <= tile_of(s.pos.y + r.y, lo.y, ny); ++y)
        for (int x = tile_of(s.pos.x - r.x, lo.x, nx); x <= tile_of(s.pos.x + r.x, lo.x, nx); ++x)
          near[std::size_t(y) * std::size_t(nx) + std::size_t(x)].push_back(&s);
    }
    int tile_x = 0, tile_y = 0;
    const auto solid = [&](vec2 p) {
      const auto& list = near[std::size_t(tile_y) * std::size_t(nx) + std::size_t(tile_x)];
      return std::any_of(list.begin(), list.end(), [&](const Shape* s) { return s->contains(p); });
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
      tile_y = y;
      for (int x = 0; x <= nx; ++x) {
        tile_x = std::min(x, nx - 1);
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
      probe.half = b.shape.half;
      const bool same = probe == b.shape && std::fabs(s.pos.x - b.shape.pos.x) < kPushMove &&
                        std::fabs(s.pos.y - b.shape.pos.y) < kPushMove && std::fabs(s.half.x - b.shape.half.x) < kPushMove &&
                        std::fabs(s.half.y - b.shape.half.y) < kPushMove && std::fabs(s.rot - b.shape.rot) < kPushTurn;
      if (same) continue;
      b.shape = s;
      const d3s_object o = object_of(s.pos, s.half, s.circle, s.rot, half_depth_, s.material, s.group);
      d3s_scene_set_object(scene_, b.object, &o);
      changed = true;
    } else {
      const auto t = std::lower_bound(tracks_.begin(), tracks_.end(), s.entity,
                                      [](const Track& a, EntityId id) { return a.entity < id; });
      added.push_back({s, -1, true, t != tracks_.end() && t->entity == s.entity});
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
    if (in.cells && !cell_blocks_.empty()) merge_cells(*in.cells);
  }
  const float half_depth = std::clamp(in.pan_depth, 0.01f, 50.0f) + 1.0f;
  const bool deeper = half_depth != half_depth_;
  half_depth_ = half_depth;
  room_ = in.room == "none" ? -1 : surface_of(in.room);

  collect(in);
  settle_zones();
  collect_cells(in.cells);

  bool changed = false;
  const vec2 cut = beyond_ || cells_beyond_ ? window_ : vec2{};
  const std::size_t count = still_.size() + cells_.size();
  const bool same = built_.shapes.size() == count && std::equal(still_.begin(), still_.end(), built_.shapes.begin()) &&
                    std::equal(cells_.begin(), cells_.end(), built_.shapes.begin() + std::ptrdiff_t(still_.size())) &&
                    built_.zones == zones_ && built_.half_depth == half_depth_ && built_.room == room_ &&
                    built_.window.x == cut.x && built_.window.y == cut.y;
  // Building takes time: a level that keeps changing (digging) is rebuilt less often the
  // bigger it is. Counted in simulation time, so a replay hears the same.
  const double gap = 0.2 + 0.0005 * double(count);
  const bool rebuild = !same && (stats_.rebuilds == 0 || now_ - last_build_ >= gap);
  if (rebuild) {
    built_ = {still_, zones_, half_depth_, room_, cut};
    built_.shapes.insert(built_.shapes.end(), cells_.begin(), cells_.end());
  } else if (!same && !moving_.empty()) {  // what the mesh still holds is not an object yet
    auto b = built_.shapes.begin();
    std::erase_if(moving_, [&](const Shape& s) {
      while (b != built_.shapes.end() && b->entity != kNoEntity && b->entity < s.entity) ++b;
      return b != built_.shapes.end() && b->entity == s.entity;
    });
  }
  if (deeper) {
    for (const Body& b : bodies_) d3s_scene_remove_object(scene_, b.object);
    bodies_.clear();
  }
  changed = sync_bodies();
  if (rebuild) {
    build();
    last_build_ = now_;
    changed = true;
  }
  stats_.still = int(built_.shapes.size());
  stats_.moving = int(bodies_.size());
  return changed;
}

vec2 AcousticGeometry::emission_point(EntityId owner, int group, vec2 pos, vec2 listener) const {
  if (owner != kNoEntity || group)
    for (const Shape& s : still_) {
      if ((s.entity != owner && s.group != group) || !s.contains(pos) || s.contains(listener)) continue;
      const float dx = listener.x - pos.x, dy = listener.y - pos.y, d = std::sqrt(dx * dx + dy * dy);
      float in = 0, out = 1;  // the shape is convex: one crossing
      for (int i = 0; i < 24; ++i) {
        const float m = (in + out) / 2;
        (s.contains({pos.x + dx * m, pos.y + dy * m}) ? in : out) = m;
      }
      const float t = std::min(1.0f, out + kGap / std::max(d, 1e-3f));
      pos = {pos.x + dx * t, pos.y + dy * t};
    }
  // Blocks of cells are coarser than the cells: feet may stand a whole block deep.
  const float sunk = std::max(kSunk, cells_.empty() ? 0.0f : cell_size_ * float(block_)) + kGap;
  const vec2 up = free_point(pos);
  const float dx = up.x - pos.x, dy = up.y - pos.y;
  return dx * dx + dy * dy <= sunk * sunk ? up : pos;
}

vec2 AcousticGeometry::free_point(vec2 p) const {
  const vec2 start = p;
  const auto inside = [&](vec2 q) -> const Shape* {
    for (const Shape& s : solids_)
      if (s.contains(q, 0.02f)) return &s;
    return nullptr;
  };
  for (int step = 0; step < 8; ++step) {  // out by the nearest edge
    const Shape* found = inside(p);
    if (!found) return p;
    const Shape& s = *found;
    const float dx = p.x - s.pos.x, dy = p.y - s.pos.y;
    if (s.circle) {
      const float d = std::sqrt(dx * dx + dy * dy), r = s.half.x + kGap;
      p = d > 1e-4f ? vec2{s.pos.x + dx * r / d, s.pos.y + dy * r / d} : vec2{s.pos.x, s.pos.y + r};
      continue;
    }
    const float c = std::cos(s.rot), sn = std::sin(s.rot);
    float x = dx * c + dy * sn, y = dy * c - dx * sn;
    if (s.half.x - std::fabs(x) < s.half.y - std::fabs(y)) x = std::copysign(s.half.x + kGap, x);
    else y = std::copysign(s.half.y + kGap, y);
    p = {s.pos.x + x * c - y * sn, s.pos.y + x * sn + y * c};
  }
  // From shape to shape and back again: look around in growing circles.
  for (float r = 0.1f; r < 60; r *= 1.2f)
    for (int i = 0; i < 24; ++i) {
      const float a = kPi / 2 + 2 * kPi * float(i) / 24;
      const vec2 q{start.x + r * std::cos(a), start.y + r * std::sin(a)};
      if (!inside(q)) return q;
    }
  return start;
}

}  // namespace d3::audio
