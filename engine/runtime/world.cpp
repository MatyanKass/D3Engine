// Running world. See world.h.
#include "runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "commands/builtin.h"
#include "core/log.h"
#include "scene/serialize_json.h"
#include "input/input.h"
#include "ui/ui_draw.h"

namespace d3 {

namespace fs = std::filesystem;

namespace {

vec2 to_world(const Transform2D& w, vec2 p) {
  const float x = p.x * w.scale.x, y = p.y * w.scale.y;
  const float c = std::cos(w.rot), s = std::sin(w.rot);
  return {w.pos.x + c * x - s * y, w.pos.y + s * x + c * y};
}

vec2 rotate(vec2 v, float a) {
  const float c = std::cos(a), s = std::sin(a);
  return {c * v.x - s * v.y, s * v.x + c * v.y};
}

vec2 normalized(vec2 v) {
  const float l = std::sqrt(v.x * v.x + v.y * v.y);
  return l > 0.0f ? vec2{v.x / l, v.y / l} : vec2{1.0f, 0.0f};
}

// Closed polygon (world, CCW after transform unless mirrored) -> surfaces.
LightShape2& add_polygon(Light2DScene& ls, const std::vector<vec2>& pts, LightSurface2::Kind kind, float ior,
                         vec3 tint, EntityId id) {
  LightShape2& shape = ls.shapes.emplace_back();
  shape.kind = kind;
  shape.ior = ior;
  shape.tint = tint;
  shape.entity = id;
  if (pts.size() < 2) return shape;
  // Signed area decides the outward side (a negative scale flips the winding).
  float area = 0.0f;
  for (std::size_t i = 0; i < pts.size(); ++i) {
    const vec2 a = pts[i], b = pts[(i + 1) % pts.size()];
    area += a.x * b.y - b.x * a.y;
  }
  const float side = area >= 0.0f ? 1.0f : -1.0f;
  for (std::size_t i = 0; i < pts.size(); ++i) {
    const vec2 a = pts[i], b = pts[(i + 1) % pts.size()];
    LightSurface2 s;
    s.kind = kind;
    s.a = a;
    s.b = b;
    s.normal = normalized({side * (b.y - a.y), -side * (b.x - a.x)});
    s.ior = ior;
    s.tint = tint;
    s.entity = id;
    ls.surfaces.push_back(s);
  }
  shape.pts = pts;
  if (side < 0.0f) std::reverse(shape.pts.begin(), shape.pts.end());  // keep CCW
  return shape;
}

std::vector<vec2> collider_outline(const Collider2D& c) {
  std::vector<vec2> pts;
  if (c.shape == ColliderShape::Box) {
    pts = {{-c.half.x, -c.half.y}, {c.half.x, -c.half.y}, {c.half.x, c.half.y}, {-c.half.x, c.half.y}};
  } else {
    const int n = 24;
    for (int i = 0; i < n; ++i) {
      const float a = 6.2831853f * float(i) / float(n);
      pts.push_back({c.radius * std::cos(a), c.radius * std::sin(a)});
    }
  }
  return pts;
}

// Mirror polyline in local space: segment a-b bent into an arc by curvature.
std::vector<vec2> mirror_polyline(const Mirror2D& m) {
  if (m.curvature == 0.0f) return {m.a, m.b};
  std::vector<vec2> pts;
  const vec2 d{m.b.x - m.a.x, m.b.y - m.a.y};
  const float len = std::sqrt(d.x * d.x + d.y * d.y);
  const vec2 n = normalized({-d.y, d.x});
  const int segs = 12;
  // Sagitta-style bulge along the left normal: convex for curvature > 0.
  const float r = 1.0f / std::fabs(m.curvature);
  const float half = std::min(len * 0.5f, r * 0.999f);
  const float sag = r - std::sqrt(r * r - half * half);
  for (int i = 0; i <= segs; ++i) {
    const float t = float(i) / float(segs);
    const float x = (t - 0.5f) * 2.0f * half;  // -half..half
    const float h = (std::sqrt(r * r - x * x) - (r - sag)) * (m.curvature > 0.0f ? 1.0f : -1.0f);
    pts.push_back({m.a.x + d.x * t + n.x * h, m.a.y + d.y * t + n.y * h});
  }
  return pts;
}

void line_sprite(std::vector<SpriteDraw>& out, vec2 a, vec2 b, float width, vec4 color, int layer) {
  const vec2 d{b.x - a.x, b.y - a.y};
  SpriteDraw s;
  s.pos = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
  s.rot = std::atan2(d.y, d.x);
  s.size = {std::sqrt(d.x * d.x + d.y * d.y) + width, width};
  s.color = color;
  s.layer = layer;
  out.push_back(s);
}

// 1 m grid lines over the view (every 5 m a bit brighter, axes brightest), on top of the scene.
void add_grid(Frame2D& f, int width, int height) {
  const float vh = f.view.view_height;
  const float vw = vh * (height > 0 ? float(width) / float(height) : 1.0f);
  const float half = 0.5f * std::sqrt(vw * vw + vh * vh);  // covers a rotated view too
  // Far from the origin a float cannot step by 1 m (ulp > 1 above ~1.7e7), and a
  // non-finite view has no grid: skip instead of looping forever.
  if (!std::isfinite(half) || !std::isfinite(f.view.center.x) || !std::isfinite(f.view.center.y) ||
      std::fabs(f.view.center.x) + half > 1.0e6f || std::fabs(f.view.center.y) + half > 1.0e6f)
    return;
  const float x0 = std::floor(f.view.center.x - half), x1 = std::ceil(f.view.center.x + half);
  const float y0 = std::floor(f.view.center.y - half), y1 = std::ceil(f.view.center.y + half);
  if ((x1 - x0) > 400.0f || (y1 - y0) > 400.0f) return;  // too dense to be useful
  const float px = vh / float(std::max(height, 1));    // one pixel in meters
  auto color = [](float v) {
    if (v == 0.0f) return vec4{1.0f, 1.0f, 1.0f, 0.55f};
    if (std::fmod(std::fabs(v), 5.0f) == 0.0f) return vec4{0.8f, 0.85f, 1.0f, 0.3f};
    return vec4{0.7f, 0.75f, 0.9f, 0.14f};
  };
  const int nx = static_cast<int>(x1 - x0), ny = static_cast<int>(y1 - y0);  // <= 400 each
  for (int i = 0; i <= nx; ++i) {
    const float x = x0 + static_cast<float>(i);
    line_sprite(f.sprites, {x, y0}, {x, y1}, px, color(x), 1999);
  }
  for (int i = 0; i <= ny; ++i) {
    const float y = y0 + static_cast<float>(i);
    line_sprite(f.sprites, {x0, y}, {x1, y}, px, color(y), 1999);
  }
}

// The cell world as one sprite with a nearest-sampled texture. Only the rectangle that
// changed since this renderer's last frame is uploaded (ICellSim::take_image_dirty).
void add_cells(const Scene& scene, ICellSim& cells, Frame2D& f, Renderer2D* renderer) {
  const std::string key = "pixel:cells/" + std::to_string(cells.entity());
  const int w = cells.width(), h = cells.height();
  if (renderer) {
    const CellRect r = cells.take_image_dirty(renderer);
    if (!r.empty()) {
      const std::vector<std::uint8_t>& img = cells.rgba();
      bool ok = false;
      const bool whole = r.x0 == 0 && r.y0 == 0 && r.x1 == w - 1 && r.y1 == h - 1;
      if (!whole) {
        const int rw = r.x1 - r.x0 + 1, rh = r.y1 - r.y0 + 1;
        std::vector<std::uint8_t> part(std::size_t(rw) * std::size_t(rh) * 4);
        for (int y = 0; y < rh; ++y)
          std::memcpy(part.data() + std::size_t(y) * std::size_t(rw) * 4,
                      img.data() + (std::size_t(r.y0 + y) * std::size_t(w) + std::size_t(r.x0)) * 4, std::size_t(rw) * 4);
        ok = renderer->update_texture_region(key, r.x0, r.y0, rw, rh, part.data());
      }
      if (!ok) renderer->set_texture_rgba(key, w, h, img);  // first frame, or the texture was lost
    }
  }
  const Entity* e = scene.find(cells.entity());
  const vec2 o = cells.origin();
  const float cs = cells.cell_size();
  SpriteDraw s;
  s.size = {float(w) * cs, float(h) * cs};
  s.pos = {o.x + 0.5f * s.size.x, o.y + 0.5f * s.size.y};
  s.layer = e && e->transform ? e->transform->layer : 0;
  s.image = key;
  f.sprites.push_back(s);
}

}  // namespace

World::World() : journal_(registry_) { register_builtin_commands(registry_); }

World::~World() { sim_.detach(); }

bool World::open(const fs::path& dir_in, std::string& error) {
  std::error_code ec;
  if (dir_in.empty()) {
    error = "no project folder given";
    return false;
  }
  const fs::path dir = fs::weakly_canonical(fs::absolute(dir_in, ec), ec);
  if (ec || dir.empty()) {
    const std::u8string u = dir_in.generic_u8string();
    error = "cannot resolve project folder '" + std::string(u.begin(), u.end()) + "'";
    return false;
  }
  if (!load_project_file(dir, project_, error)) return false;
  SceneIoError io;
  if (!load_scene_folder(dir / project_.main_scene, scene_, io)) {
    error = project_.main_scene + "/" + io.text();
    return false;
  }
  ctx_.registry = &registry_;
  ctx_.journal = &journal_;
  ctx_.scene = &scene_;
  ctx_.project = &project_;
  ctx_.fs_root = dir;
  ctx_.session = "runtime";
  journal_.bind(ctx_);
  return sim_.attach(ctx_, error);
}

void World::step() {
  if (!sim_.attached()) return;
  // Hot reload: twice a second look for added, removed and edited scripts (spec 4.5).
  if (sim_.steps() % 30 == 29) sim_.sync_scripts();
  sim_.step(dt());
}

Light2DScene light_scene_of(const Scene& scene) {
  Light2DScene ls;
  for (const auto& [id, e] : scene.entities()) {
    const Transform2D w = scene.world_transform(id);
    if (e.light) {
      const Light2D& l = *e.light;
      LightSource2 s;
      s.kind = l.kind == Light2D::Beam ? LightSource2::Beam : l.kind == Light2D::Spot ? LightSource2::Spot
                                                                                       : LightSource2::Point;
      s.pos = to_world(w, l.pos);
      s.dir = normalized(rotate(l.dir, w.rot));
      s.width = l.width * std::fabs(w.scale.y);
      s.spread = l.spread;
      s.power = l.power;
      s.temperature_k = l.temperature_k;
      s.spectral = l.spectral;
      s.entity = id;
      ls.lights.push_back(s);
    }
    if (e.mirror) {
      std::vector<vec2> local = e.mirror->polygon.empty() ? mirror_polyline(*e.mirror) : e.mirror->polygon;
      std::vector<vec2> pts;
      for (vec2 p : local) pts.push_back(to_world(w, p));
      if (!e.mirror->polygon.empty()) {
        add_polygon(ls, pts, LightSurface2::Mirror, 1.0f, e.mirror->albedo, id).roughness = e.mirror->roughness;
      } else {
        LightShape2& shape = ls.shapes.emplace_back();
        shape.kind = LightSurface2::Mirror;
        shape.pts = pts;
        shape.closed = false;
        shape.tint = e.mirror->albedo;
        shape.roughness = e.mirror->roughness;
        shape.entity = id;
        for (std::size_t i = 1; i < pts.size(); ++i) {
          LightSurface2 s;
          s.kind = LightSurface2::Mirror;
          s.a = pts[i - 1];
          s.b = pts[i];
          s.normal = normalized({-(s.b.y - s.a.y), s.b.x - s.a.x});
          s.tint = e.mirror->albedo;
          s.entity = id;
          ls.surfaces.push_back(s);
        }
      }
      continue;
    }
    if (e.glass) {
      std::vector<vec2> local = e.glass->polygon;
      if (local.empty() && e.collider) local = collider_outline(*e.collider);
      std::vector<vec2> pts;
      for (vec2 p : local) pts.push_back(to_world(w, p));
      LightShape2& g = add_polygon(ls, pts, LightSurface2::Glass, e.glass->ior_d, e.glass->albedo, id);
      g.abbe = e.glass->abbe;
      g.roughness = e.glass->roughness;
      g.bevel = e.glass->bevel;
      g.height = e.glass->height;
      continue;
    }
    if (e.collider && !e.collider->sensor) {
      std::vector<vec2> pts;
      for (vec2 p : collider_outline(*e.collider)) pts.push_back(to_world(w, p));
      const vec3 albedo = e.sprite ? vec3{e.sprite->tint.x, e.sprite->tint.y, e.sprite->tint.z} : vec3{0.6f, 0.6f, 0.6f};
      add_polygon(ls, pts, LightSurface2::Solid, 1.0f, albedo, id);
    }
  }
  return ls;
}

void build_scene_frame(const Scene& scene, Frame2D& f, ILight2DBackend& light, int width, int height,
                       Renderer2D* renderer, bool offline, const FrameOptions* opt) {
  f.sprites.clear();
  f.ui.clear();
  // Camera: the requested one, else the first.
  f.view = View2D{};
  for (const auto& [id, e] : scene.entities()) {
    if (!e.camera || (opt && opt->camera != kNoEntity && opt->camera != id)) continue;
    const Transform2D w = scene.world_transform(id);
    f.view.center = w.pos;
    f.view.rot = w.rot;
    const float zoom = e.camera->zoom > 1e-4f ? e.camera->zoom : 1.0f;
    f.view.view_height = e.camera->view_height / zoom;
    break;
  }
  if (opt && opt->use_region) {  // fit the box, keep the aspect of the target
    const float bw = std::max(std::fabs(opt->region_max.x - opt->region_min.x), 1e-3f);
    const float bh = std::max(std::fabs(opt->region_max.y - opt->region_min.y), 1e-3f);
    const float aspect = height > 0 ? float(width) / float(height) : 1.0f;
    f.view.center = {(opt->region_min.x + opt->region_max.x) * 0.5f, (opt->region_min.y + opt->region_max.y) * 0.5f};
    f.view.rot = 0.0f;
    f.view.view_height = std::max(bh, bw / aspect);
  }
  for (const auto& [id, e] : scene.entities()) {
    const Transform2D w = scene.world_transform(id);
    if (e.sprite) {
      SpriteDraw s;
      s.pos = w.pos;
      s.rot = w.rot;
      s.size = {e.sprite->size.x * w.scale.x, e.sprite->size.y * w.scale.y};
      s.color = e.sprite->tint;
      s.layer = w.layer;
      s.image = e.sprite->image;
      f.sprites.push_back(s);
    }
    if (e.mirror) {
      const Mirror2D& m = *e.mirror;
      std::vector<vec2> local = m.polygon.empty() ? mirror_polyline(m) : m.polygon;
      if (!m.polygon.empty()) local.push_back(local.front());
      const vec4 c{m.albedo.x * 0.85f, m.albedo.y * 0.9f, m.albedo.z, 1.0f};
      for (std::size_t i = 1; i < local.size(); ++i)
        line_sprite(f.sprites, to_world(w, local[i - 1]), to_world(w, local[i]), 0.08f, c, w.layer);
    }
    if (e.glass) {
      std::vector<vec2> local = e.glass->polygon;
      if (local.empty() && e.collider) local = collider_outline(*e.collider);
      if (!e.sprite && e.glass->polygon.empty() && e.collider && e.collider->shape == ColliderShape::Box) {
        SpriteDraw s;  // translucent body
        s.pos = w.pos;
        s.rot = w.rot;
        s.size = {2 * e.collider->half.x * w.scale.x, 2 * e.collider->half.y * w.scale.y};
        s.color = {e.glass->albedo.x * 0.55f, e.glass->albedo.y * 0.75f, e.glass->albedo.z * 0.9f, 0.22f};
        s.layer = w.layer;
        f.sprites.push_back(s);
      }
      const vec4 c{0.7f, 0.9f, 1.0f, 0.8f};
      for (std::size_t i = 0; i < local.size(); ++i)
        line_sprite(f.sprites, to_world(w, local[i]), to_world(w, local[(i + 1) % local.size()]), 0.03f, c, w.layer);
    }
  }
  if (opt && opt->cells) add_cells(scene, *opt->cells, f, renderer);
  if (opt && opt->physics) {  // ropes and soft bodies
    std::vector<std::pair<vec2, vec2>> lines;
    opt->physics->extra_lines(lines);
    for (const auto& [a, b] : lines) line_sprite(f.sprites, a, b, 0.03f, vec4{0.86f, 0.74f, 0.52f, 1.0f}, 10);
  }
  // Text components and the screen-space UI (engine/ui).
  append_text_and_ui(scene, renderer ? renderer->asset_root() : std::filesystem::path(), f, width, height);
  if (opt && opt->grid) add_grid(f, width, height);
  if (opt && opt->labels) {
    const ScreenView sv{f.view.center, f.view.rot, f.view.view_height};
    const float label_px = std::clamp(float(height) / 40.0f, 13.0f, 24.0f);
    std::size_t n = 0;
    for (const auto& [id, e] : scene.entities()) {
      const Transform2D w = scene.world_transform(id);
      const float r = f.view.view_height * 0.012f;
      SpriteDraw s;
      s.pos = w.pos;
      s.size = {2 * r, 2 * r};
      s.color = {1.0f, 0.85f, 0.2f, 0.95f};
      s.image = "builtin:circle";
      s.layer = 2000;
      f.sprites.push_back(s);
      // The entity's id and name next to its marker, as real text.
      if (++n > 200) continue;
      const vec2 px = world_to_screen(sv, w.pos, width, height);
      if (px.x < -200 || px.y < -50 || px.x > float(width) || px.y > float(height)) continue;
      append_ui_label(f, std::to_string(id) + " " + e.name, px.x + float(height) * 0.012f + 6.0f, px.y - label_px * 0.6f,
                      label_px, {1.0f, 0.9f, 0.45f, 1.0f});
    }
  }
  light.set_scene(light_scene_of(scene));
  LightFrame lf;
  lf.view = f.view;
  lf.width = width;
  lf.height = height;
  lf.overlay = &f.sprites;
  lf.renderer = renderer;
  lf.offline = offline;
  light.render(lf);
}

}  // namespace d3
