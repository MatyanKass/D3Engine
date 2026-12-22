#include "light2p/scene_bridge.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "scene/scene.h"

namespace d3 {

using light2p::Layer;
using light2p::LayerStack;
using light2p::Light;
using light2p::Rgb;

int StackMap::stack_of(int scene_layer) const {
  for (std::size_t i = 0; i < layer_index.size(); ++i)
    if (layer_index[i] == scene_layer) return static_cast<int>(i);
  return -1;
}

namespace {

// Color of a black body, normalized to its brightest channel (approximation good
// enough for lamps; view only).
Rgb kelvin_to_rgb(float k) {
  const double t = std::clamp(static_cast<double>(k), 1000.0, 40000.0) / 100.0;
  double r, g, b;
  r = t <= 66.0 ? 255.0 : 329.698727446 * std::pow(t - 60.0, -0.1332047592);
  g = t <= 66.0 ? 99.4708025861 * std::log(t) - 161.1195681661 : 288.1221695283 * std::pow(t - 60.0, -0.0755148492);
  b = t >= 66.0 ? 255.0 : (t <= 19.0 ? 0.0 : 138.5177312231 * std::log(t - 10.0) - 305.0447927307);
  auto lin = [](double v) {
    v = std::clamp(v, 0.0, 255.0) / 255.0;
    return static_cast<float>(std::pow(v, 2.2));
  };
  return {lin(r), lin(g), lin(b)};
}

struct Image {
  int w = 0, h = 0;
  std::vector<std::uint8_t> px;
  bool ok = false;
};

vec2 rotate(vec2 v, float c, float s) { return {v.x * c - v.y * s, v.x * s + v.y * c}; }

}  // namespace

bool build_layer_stack(const Scene& scene, const StackView& view, const ImageLoader* images, LayerStack& out,
                       StackMap& map, std::string& error) {
  if (view.width < 1 || view.height < 1 || view.width > 8192 || view.height > 8192) {
    error = "width and height must be 1..8192";
    return false;
  }
  LayerStack s;
  s.width = view.width;
  s.height = view.height;
  s.lighting = scene.layers.lighting;
  s.ambient = {scene.layers.ambient.x, scene.layers.ambient.y, scene.layers.ambient.z};
  const float aspect = static_cast<float>(view.width) / static_cast<float>(view.height);

  // The frame: an explicit region, the camera, or the bounds of everything drawn.
  if (view.use_region) {
    s.x0 = std::min(view.region_min.x, view.region_max.x);
    s.x1 = std::max(view.region_min.x, view.region_max.x);
    s.y0 = std::min(view.region_min.y, view.region_max.y);
    s.y1 = std::max(view.region_min.y, view.region_max.y);
  } else {
    const Entity* cam = nullptr;
    EntityId cam_id = kNoEntity;
    if (view.camera != kNoEntity) {
      cam = scene.find(view.camera);
      cam_id = view.camera;
      if (!cam || !cam->camera) {
        error = "entity " + std::to_string(view.camera) + " has no Camera2D";
        return false;
      }
    } else {
      for (const auto& [id, e] : scene.entities())
        if (e.camera) {
          cam = &e;
          cam_id = id;
          break;
        }
    }
    if (cam) {
      const Transform2D w = scene.world_transform(cam_id);
      const float h = cam->camera->view_height / std::max(1e-6f, cam->camera->zoom);
      s.x0 = w.pos.x - h * aspect * 0.5f;
      s.x1 = w.pos.x + h * aspect * 0.5f;
      s.y0 = w.pos.y - h * 0.5f;
      s.y1 = w.pos.y + h * 0.5f;
    } else {
      bool any = false;
      for (const auto& [id, e] : scene.entities()) {
        if (!e.sprite) continue;
        const Transform2D w = scene.world_transform(id);
        const float r = 0.5f * std::hypot(e.sprite->size.x * w.scale.x, e.sprite->size.y * w.scale.y);
        s.x0 = any ? std::min(s.x0, w.pos.x - r) : w.pos.x - r;
        s.x1 = any ? std::max(s.x1, w.pos.x + r) : w.pos.x + r;
        s.y0 = any ? std::min(s.y0, w.pos.y - r) : w.pos.y - r;
        s.y1 = any ? std::max(s.y1, w.pos.y + r) : w.pos.y + r;
        any = true;
      }
      if (!any) {
        s.x0 = -8;
        s.x1 = 8;
        s.y0 = -4.5f;
        s.y1 = 4.5f;
      }
    }
  }
  if (!(s.x1 - s.x0 > 1e-4f) || !(s.y1 - s.y0 > 1e-4f) || !(std::fabs(s.x0) < 1e9f && std::fabs(s.x1) < 1e9f &&
                                                             std::fabs(s.y0) < 1e9f && std::fabs(s.y1) < 1e9f)) {
    error = "the frame is empty or not finite";
    return false;
  }

  // One stack layer per scene layer index that is defined or used.
  std::map<int, int> stack_of;  // scene layer index -> stack index
  auto layer_for = [&](int index) {
    if (auto it = stack_of.find(index); it != stack_of.end()) return it->second;
    const LayerDef d = scene.layers.get(index);
    const int si = s.add_layer(d.name.empty() ? "Layer " + std::to_string(index) : d.name, d.z, d.thickness);
    Layer& l = s.layers[static_cast<std::size_t>(si)];
    l.lit = d.lit;
    l.facing = d.facing;
    light2p::parse_shadow_mode(d.shadows, l.shadows);
    l.shadow_opacity = d.shadow_opacity;
    l.shadow_tint = {d.shadow_tint.x, d.shadow_tint.y, d.shadow_tint.z};
    l.shadow_softness = d.shadow_softness;
    l.skin = d.skin;
    stack_of.emplace(index, si);
    map.layer_index.push_back(index);
    return si;
  };
  for (const auto& [index, d] : scene.layers.defs) layer_for(index);
  for (const auto& [id, e] : scene.entities())
    if (e.transform && (e.sprite || e.light_map)) layer_for(e.transform->layer);
  // Links between layers name scene indices; a link to a layer that has nothing is dropped.
  for (const auto& [index, si] : stack_of) {
    const LayerDef d = scene.layers.get(index);
    Layer& l = s.layers[static_cast<std::size_t>(si)];
    for (int target : d.casts_onto)
      if (auto it = stack_of.find(target); it != stack_of.end()) l.casts_onto.push_back(it->second);
    if (!d.casts_onto.empty() && l.casts_onto.empty()) l.shadows = light2p::ShadowMode::Receive;  // nobody left to shade
    if (d.has_proxy)
      if (auto it = stack_of.find(d.proxy); it != stack_of.end() && it->second != si) l.proxy = it->second;
  }

  // Paint the entities, id order (later ones cover earlier ones within a layer).
  std::map<std::string, Image> cache;
  const float sx = (s.x1 - s.x0) / static_cast<float>(s.width), sy = (s.y1 - s.y0) / static_cast<float>(s.height);
  for (const auto& [id, e] : scene.entities()) {
    if (!e.transform) continue;
    const bool visible = e.sprite.has_value();
    if (!visible && !(e.light_map && e.collider)) continue;
    const Transform2D w = scene.world_transform(id);
    bool circle = false;
    vec2 half{};
    const Image* img = nullptr;
    bool decoration = false;  // glow/beam sprites are light effects, not things
    if (visible) {
      const Sprite& sp = *e.sprite;
      half = {0.5f * sp.size.x * std::fabs(w.scale.x), 0.5f * sp.size.y * std::fabs(w.scale.y)};
      circle = sp.image == "builtin:circle";
      decoration = sp.image == "builtin:glow" || sp.image == "builtin:beam";
      if (!sp.image.empty() && sp.image.rfind("builtin:", 0) != 0 && images && *images) {
        auto it = cache.find(sp.image);
        if (it == cache.end()) {
          Image im;
          im.ok = (*images)(sp.image, im.w, im.h, im.px) && im.w > 0 && im.h > 0 &&
                  im.px.size() == static_cast<std::size_t>(im.w) * static_cast<std::size_t>(im.h) * 4;
          it = cache.emplace(sp.image, std::move(im)).first;
        }
        if (it->second.ok) img = &it->second;
      }
    } else {
      circle = e.collider->shape == ColliderShape::Circle;
      half = circle ? vec2{e.collider->radius * std::fabs(w.scale.x), e.collider->radius * std::fabs(w.scale.y)}
                    : vec2{e.collider->half.x * std::fabs(w.scale.x), e.collider->half.y * std::fabs(w.scale.y)};
    }
    if (decoration || !(half.x > 0.0f) || !(half.y > 0.0f)) continue;
    if (!(std::fabs(w.pos.x) < 1e9f && std::fabs(w.pos.y) < 1e9f && half.x < 1e9f && half.y < 1e9f)) continue;
    const int si = layer_for(e.transform->layer);
    Layer& l = s.layers[static_cast<std::size_t>(si)];
    const float c = std::cos(w.rot), sn = std::sin(w.rot);
    const float reach = std::hypot(half.x, half.y);
    const int i0 = std::max(0, static_cast<int>(std::floor((w.pos.x - reach - s.x0) / sx)));
    const int i1 = std::min(s.width, static_cast<int>(std::ceil((w.pos.x + reach - s.x0) / sx)) + 1);
    const int j0 = std::max(0, static_cast<int>(std::floor((s.y1 - (w.pos.y + reach)) / sy)));
    const int j1 = std::min(s.height, static_cast<int>(std::ceil((s.y1 - (w.pos.y - reach)) / sy)) + 1);
    const vec4 tint = visible ? e.sprite->tint : vec4{0, 0, 0, 0};
    const Rgb transmit = e.light_map ? Rgb{e.light_map->transmit.x, e.light_map->transmit.y, e.light_map->transmit.z} : Rgb{};
    const float dnear = e.light_map ? e.light_map->depth_near : 0.0f, dfar = e.light_map ? e.light_map->depth_far : 1.0f;
    for (int j = j0; j < j1; ++j)
      for (int i = i0; i < i1; ++i) {
        const float px = s.x0 + (static_cast<float>(i) + 0.5f) * sx, py = s.y1 - (static_cast<float>(j) + 0.5f) * sy;
        const vec2 local = rotate({px - w.pos.x, py - w.pos.y}, c, -sn);
        const float u = local.x / half.x, v = local.y / half.y;
        if (circle ? u * u + v * v > 1.0f : (std::fabs(u) > 1.0f || std::fabs(v) > 1.0f)) continue;
        float r = tint.x, g = tint.y, b = tint.z, a = tint.w;
        if (img) {
          const int tx = std::clamp(static_cast<int>((u * 0.5f + 0.5f) * static_cast<float>(img->w)), 0, img->w - 1);
          const int ty = std::clamp(static_cast<int>((0.5f - v * 0.5f) * static_cast<float>(img->h)), 0, img->h - 1);
          const std::uint8_t* p = &img->px[(static_cast<std::size_t>(ty) * static_cast<std::size_t>(img->w) + static_cast<std::size_t>(tx)) * 4];
          r *= static_cast<float>(p[0]) / 255.0f;
          g *= static_cast<float>(p[1]) / 255.0f;
          b *= static_cast<float>(p[2]) / 255.0f;
          a *= static_cast<float>(p[3]) / 255.0f;
        }
        const std::size_t k = static_cast<std::size_t>(j) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(i);
        if (visible) {
          if (a <= 0.0f) continue;
          const float old = l.albedo[k * 4 + 3];
          l.albedo[k * 4] += (r - l.albedo[k * 4]) * a;
          l.albedo[k * 4 + 1] += (g - l.albedo[k * 4 + 1]) * a;
          l.albedo[k * 4 + 2] += (b - l.albedo[k * 4 + 2]) * a;
          l.albedo[k * 4 + 3] = old + a * (1.0f - old);
          if (a < 0.5f && !e.light_map) continue;  // faint pixels of a plain sprite do not block
        }
        l.transmit[k * 3] = transmit.r;
        l.transmit[k * 3 + 1] = transmit.g;
        l.transmit[k * 3 + 2] = transmit.b;
        if (dnear > 0.0f || dfar < 1.0f || !l.depth.empty()) {
          if (l.depth.empty()) {
            l.depth.resize(static_cast<std::size_t>(s.width) * static_cast<std::size_t>(s.height) * 2);
            for (std::size_t q = 0; q < l.depth.size(); q += 2) {
              l.depth[q] = 0.0f;
              l.depth[q + 1] = 1.0f;
            }
          }
          l.depth[k * 2] = dnear;
          l.depth[k * 2 + 1] = dfar;
        }
      }
  }

  // Lights.
  for (const auto& [id, e] : scene.entities()) {
    if (!e.light) continue;
    const Light2D& src = *e.light;
    const Transform2D w = scene.world_transform(id);
    const float c = std::cos(w.rot), sn = std::sin(w.rot);
    const vec2 offset = rotate({src.pos.x * w.scale.x, src.pos.y * w.scale.y}, c, sn);
    const vec2 dir = rotate(src.dir, c, sn);
    Light g;
    g.x = w.pos.x + offset.x;
    g.y = w.pos.y + offset.y;
    g.z = scene.layers.get(e.transform ? e.transform->layer : 0).z + src.depth;
    g.dx = dir.x;
    g.dy = dir.y;
    g.dz = src.dir_depth;
    g.color = kelvin_to_rgb(src.temperature_k);
    g.power = src.power;
    g.radius = src.radius;
    g.casts_shadows = src.casts_shadows;
    switch (src.kind) {
      case Light2D::Point: g.kind = light2p::LightKind::Point; break;
      case Light2D::Spot:
        g.kind = light2p::LightKind::Spot;
        g.cone = src.spread > 0.0f ? src.spread : 0.5f;
        break;
      case Light2D::Beam:
        g.kind = light2p::LightKind::Spot;
        g.cone = 0.06f;
        g.cone_soft = 0.03f;
        break;
      case Light2D::Sun: g.kind = light2p::LightKind::Directional; break;
    }
    if (g.kind != light2p::LightKind::Point && g.dx * g.dx + g.dy * g.dy + g.dz * g.dz < 1e-12f) g.dz = 1.0f;
    s.lights.push_back(g);
    map.light_entity.push_back(id);
  }

  if (const std::string bad = s.validate(); !bad.empty()) {
    error = bad;
    return false;
  }
  out = std::move(s);
  return true;
}

std::vector<ProbeLight> probe_point(const LayerStack& stack, const StackMap& map, int stack_layer, float x, float y) {
  std::vector<ProbeLight> out;
  if (stack_layer < 0 || stack_layer >= static_cast<int>(stack.layers.size())) return out;
  // One-light, one-pixel copies of the question: reuse the reference renderer through
  // transmittance(), and find the blockers by letting every layer cast alone.
  LayerStack s = stack;  // rasters are shared by value; a probe is a rare, interactive call
  const light2p::Quality q = light2p::quality_fast();
  const float pz = s.layers[static_cast<std::size_t>(stack_layer)].z;
  for (std::size_t li = 0; li < s.lights.size(); ++li) {
    const Light& g = s.lights[li];
    ProbeLight p;
    p.entity = li < map.light_entity.size() ? map.light_entity[li] : kNoEntity;
    float lx = g.x, ly = g.y, lz = g.z, e = 0.0f;
    if (g.kind == light2p::LightKind::Directional) {
      const float len = std::sqrt(g.dx * g.dx + g.dy * g.dy + g.dz * g.dz);
      const float reach = 4.0f * ((s.x1 - s.x0) + (s.y1 - s.y0)) + 100.0f;
      lx = x - g.dx / len * reach;
      ly = y - g.dy / len * reach;
      lz = pz - g.dz / len * reach;
      e = g.power;
    } else {
      const float d2 = (x - g.x) * (x - g.x) + (y - g.y) * (y - g.y) + (pz - g.z) * (pz - g.z);
      const float r0 = std::max(g.radius, 0.05f);
      e = g.power / (d2 + r0 * r0);
    }
    p.unshadowed = {e * g.color.r, e * g.color.g, e * g.color.b};
    p.transmit = g.casts_shadows ? light2p::transmittance(s, stack_layer, x, y, pz, lx, ly, lz, q) : Rgb{1, 1, 1};
    if (g.casts_shadows) {
      std::vector<light2p::ShadowMode> saved;
      for (const Layer& l : s.layers) saved.push_back(l.shadows);
      for (std::size_t o = 0; o < s.layers.size(); ++o) {
        for (std::size_t k = 0; k < s.layers.size(); ++k)
          s.layers[k].shadows = k == o ? saved[k] : light2p::ShadowMode::None;
        const Rgb t = light2p::transmittance(s, stack_layer, x, y, pz, lx, ly, lz, q);
        if (t.r + t.g + t.b < 2.999f && o < map.layer_index.size()) p.blocked_by.push_back(map.layer_index[o]);
      }
      for (std::size_t k = 0; k < s.layers.size(); ++k) s.layers[k].shadows = saved[k];
    }
    out.push_back(std::move(p));
  }
  return out;
}

}  // namespace d3
