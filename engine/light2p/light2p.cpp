#include "light2p/light2p.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <thread>

namespace d3::light2p {

namespace {

constexpr float kEps = 1e-6f;

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline bool finite(float v) { return v == v && v - v == 0.0f; }

bool casts(ShadowMode m) { return m == ShadowMode::Cast || m == ShadowMode::CastReceive; }
bool receives(ShadowMode m) { return m == ShadowMode::Receive || m == ShadowMode::CastReceive; }

// Points on the source, in [-1,1]^2: the centers of a k x k grid. No trigonometry,
// so the pattern is bit-identical on every platform.
std::vector<std::pair<float, float>> source_pattern(int samples) {
  int k = 1;
  while (k * k < samples) ++k;
  std::vector<std::pair<float, float>> out;
  for (int j = 0; j < k; ++j)
    for (int i = 0; i < k; ++i)
      out.push_back({(static_cast<float>(i) + 0.5f) / static_cast<float>(k) * 2.0f - 1.0f,
                     (static_cast<float>(j) + 0.5f) / static_cast<float>(k) * 2.0f - 1.0f});
  if (k == 1) out[0] = {0.0f, 0.0f};
  return out;
}

struct Texel {
  float tr, tg, tb, dnear, dfar;
};

inline bool fetch(const LayerStack& s, const Layer& l, float x, float y, Texel& t) {
  const float u = (x - s.x0) / (s.x1 - s.x0), v = (s.y1 - y) / (s.y1 - s.y0);
  if (!(u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f)) return false;  // also false for NaN
  const int ix = static_cast<int>(u * static_cast<float>(s.width)), iy = static_cast<int>(v * static_cast<float>(s.height));
  const std::size_t i = static_cast<std::size_t>(iy) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(ix);
  t.tr = l.transmit[i * 3];
  t.tg = l.transmit[i * 3 + 1];
  t.tb = l.transmit[i * 3 + 2];
  if (l.depth.empty()) {
    t.dnear = 0.0f;
    t.dfar = 1.0f;
  } else {
    t.dnear = l.depth[i * 2];
    t.dfar = l.depth[i * 2 + 1];
  }
  return true;
}

bool affects(const Light& light, int layer) {
  return light.layers.empty() || std::find(light.layers.begin(), light.layers.end(), layer) != light.layers.end();
}

}  // namespace

const char* shadow_mode_name(ShadowMode m) {
  switch (m) {
    case ShadowMode::CastReceive: return "cast_receive";
    case ShadowMode::Cast: return "cast";
    case ShadowMode::Receive: return "receive";
    case ShadowMode::None: return "none";
  }
  return "cast_receive";
}

bool parse_shadow_mode(const std::string& s, ShadowMode& out) {
  for (ShadowMode m : {ShadowMode::CastReceive, ShadowMode::Cast, ShadowMode::Receive, ShadowMode::None})
    if (s == shadow_mode_name(m)) {
      out = m;
      return true;
    }
  return false;
}

int LayerStack::add_layer(const std::string& name, float z, float thickness) {
  Layer l;
  l.name = name;
  l.z = z;
  l.thickness = thickness;
  const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  l.albedo.assign(n * 4, 0.0f);
  l.transmit.assign(n * 3, 1.0f);
  layers.push_back(std::move(l));
  return static_cast<int>(layers.size()) - 1;
}

std::string LayerStack::validate() const {
  if (width < 1 || height < 1 || width > 16384 || height > 16384) return "size must be 1..16384 pixels";
  if (!(finite(x0) && finite(x1) && finite(y0) && finite(y1)) || !(x0 < x1) || !(y0 < y1))
    return "world rectangle must be finite with x0 < x1 and y0 < y1";
  const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const int count = static_cast<int>(layers.size());
  for (int i = 0; i < count; ++i) {
    const Layer& l = layers[static_cast<std::size_t>(i)];
    const std::string who = "layer " + std::to_string(i) + " '" + l.name + "': ";
    if (!finite(l.z) || !finite(l.thickness) || l.thickness < 0.0f) return who + "z/thickness must be finite, thickness >= 0";
    if (l.albedo.size() != n * 4 || l.transmit.size() != n * 3) return who + "raster size does not match the stack";
    if (!l.depth.empty() && l.depth.size() != n * 2) return who + "depth raster size does not match the stack";
    if (!finite(l.shadow_opacity) || !finite(l.shadow_softness) || !finite(l.skin) || !finite(l.facing))
      return who + "shadow properties must be finite";
    for (int r : l.casts_onto)
      if (r < 0 || r >= count) return who + "casts_onto names layer " + std::to_string(r) + " which does not exist";
    if (l.proxy >= count || l.proxy == i) return who + "proxy must be another existing layer";
    // A proxy chain must end: A -> B -> A would mean nobody casts.
    int hops = 0;
    for (int p = l.proxy; p >= 0; p = layers[static_cast<std::size_t>(p)].proxy)
      if (++hops > count) return who + "proxy chain is a cycle";
  }
  for (std::size_t i = 0; i < lights.size(); ++i) {
    const Light& g = lights[i];
    const std::string who = "light " + std::to_string(i) + ": ";
    if (!(finite(g.x) && finite(g.y) && finite(g.z) && finite(g.dx) && finite(g.dy) && finite(g.dz) && finite(g.power) &&
          finite(g.radius) && finite(g.cone) && finite(g.cone_soft)))
      return who + "values must be finite";
    if (g.kind != LightKind::Point && g.dx * g.dx + g.dy * g.dy + g.dz * g.dz < 1e-12f) return who + "direction is zero";
    for (int r : g.layers)
      if (r < 0 || r >= count) return who + "names layer " + std::to_string(r) + " which does not exist";
  }
  return "";
}

namespace {

template <class F>
void for_pixels_in(LayerStack& s, float ax, float ay, float bx, float by, F&& f) {
  if (ax > bx) std::swap(ax, bx);
  if (ay > by) std::swap(ay, by);
  const float sx = static_cast<float>(s.width) / (s.x1 - s.x0), sy = static_cast<float>(s.height) / (s.y1 - s.y0);
  const int i0 = std::max(0, static_cast<int>(std::floor((ax - s.x0) * sx + 0.5f)));
  const int i1 = std::min(s.width, static_cast<int>(std::floor((bx - s.x0) * sx + 0.5f)));
  const int j0 = std::max(0, static_cast<int>(std::floor((s.y1 - by) * sy + 0.5f)));
  const int j1 = std::min(s.height, static_cast<int>(std::floor((s.y1 - ay) * sy + 0.5f)));
  for (int j = j0; j < j1; ++j)
    for (int i = i0; i < i1; ++i) {
      const float wx = s.x0 + (static_cast<float>(i) + 0.5f) / sx, wy = s.y1 - (static_cast<float>(j) + 0.5f) / sy;
      f(static_cast<std::size_t>(j) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(i), wx, wy);
    }
}

void paint(Layer& l, std::size_t i, Rgb albedo, Rgb transmit, float alpha, float dnear, float dfar) {
  l.albedo[i * 4] = albedo.r;
  l.albedo[i * 4 + 1] = albedo.g;
  l.albedo[i * 4 + 2] = albedo.b;
  l.albedo[i * 4 + 3] = alpha;
  l.transmit[i * 3] = transmit.r;
  l.transmit[i * 3 + 1] = transmit.g;
  l.transmit[i * 3 + 2] = transmit.b;
  if (dnear > 0.0f || dfar < 1.0f || !l.depth.empty()) {
    if (l.depth.empty()) {
      l.depth.resize(l.transmit.size() / 3 * 2);
      for (std::size_t k = 0; k < l.depth.size(); k += 2) {
        l.depth[k] = 0.0f;
        l.depth[k + 1] = 1.0f;
      }
    }
    l.depth[i * 2] = dnear;
    l.depth[i * 2 + 1] = dfar;
  }
}

}  // namespace

void fill_rect(LayerStack& s, int layer, float ax, float ay, float bx, float by, Rgb albedo, Rgb transmit, float alpha,
               float depth_near, float depth_far) {
  Layer& l = s.layers.at(static_cast<std::size_t>(layer));
  for_pixels_in(s, ax, ay, bx, by,
                [&](std::size_t i, float, float) { paint(l, i, albedo, transmit, alpha, depth_near, depth_far); });
}

void fill_circle(LayerStack& s, int layer, float cx, float cy, float radius, Rgb albedo, Rgb transmit, float alpha) {
  Layer& l = s.layers.at(static_cast<std::size_t>(layer));
  for_pixels_in(s, cx - radius, cy - radius, cx + radius, cy + radius, [&](std::size_t i, float wx, float wy) {
    if ((wx - cx) * (wx - cx) + (wy - cy) * (wy - cy) <= radius * radius) paint(l, i, albedo, transmit, alpha, 0.0f, 1.0f);
  });
}

void cut_rect(LayerStack& s, int layer, float ax, float ay, float bx, float by, bool erase) {
  Layer& l = s.layers.at(static_cast<std::size_t>(layer));
  for_pixels_in(s, ax, ay, bx, by, [&](std::size_t i, float, float) {
    l.transmit[i * 3] = l.transmit[i * 3 + 1] = l.transmit[i * 3 + 2] = 1.0f;
    if (erase) l.albedo[i * 4 + 3] = 0.0f;
  });
}

Quality quality_fast() {
  Quality q;
  q.light_samples = 1;
  return q;
}
Quality quality_default() { return Quality{}; }
Quality quality_offline() {
  Quality q;
  q.light_samples = 16;
  q.step_px = 0.5f;
  q.max_steps = 1024;
  return q;
}

Rgb transmittance(const LayerStack& s, int receiver, float px, float py, float pz, float lx, float ly, float lz,
                  const Quality& q, std::uint64_t* steps) {
  Rgb t{1.0f, 1.0f, 1.0f};
  const float ddx = lx - px, ddy = ly - py, ddz = lz - pz;
  const float dxy = std::sqrt(ddx * ddx + ddy * ddy);
  const float px_size = s.pixel_size() * (q.step_px > 0.05f ? q.step_px : 0.05f);
  const int count = static_cast<int>(s.layers.size());
  const Layer& recv = s.layers[static_cast<std::size_t>(receiver)];
  std::uint64_t local_steps = 0;

  for (int o = 0; o < count; ++o) {
    const Layer& l = s.layers[static_cast<std::size_t>(o)];
    if (!casts(l.shadows) || l.proxy >= 0) continue;  // a layer with a proxy lets its proxy cast instead
    if (recv.proxy == o) continue;                     // a layer is not shadowed by its own stand-in
    if (!l.casts_onto.empty() && std::find(l.casts_onto.begin(), l.casts_onto.end(), receiver) == l.casts_onto.end())
      continue;

    // Part of the ray P(0) -> L(1) that lies inside this layer's slab.
    const float a = l.z - l.thickness * 0.5f, b = l.z + l.thickness * 0.5f;
    float s0 = 0.0f, s1 = 1.0f;
    const bool light_in_slab = lz >= a - kEps && lz <= b + kEps;
    if (std::fabs(ddz) < kEps) {
      if (pz < a - kEps || pz > b + kEps) continue;
    } else {
      float ta = (a - pz) / ddz, tb = (b - pz) / ddz;
      if (ta > tb) std::swap(ta, tb);
      s0 = std::max(0.0f, ta);
      s1 = std::min(1.0f, tb);
      if (s0 > s1) continue;
    }
    const bool own = o == receiver;
    // Light from outside falls on the face of the receiving layer: its own slab does not shade it.
    if (own && !light_in_slab) continue;

    const float span = dxy * (s1 - s0);
    int n = static_cast<int>(span / px_size) + 1;
    if (n < 2 && s1 > s0) n = 2;
    if (n > q.max_steps) n = q.max_steps;
    const float inv_thick = b > a ? 1.0f / (b - a) : 0.0f;

    float mr = 1.0f, mg = 1.0f, mb = 1.0f;
    bool in_skin = own;  // light enters the receiver's own solid pixels up to `skin` meters
    for (int i = 0; i < n; ++i) {
      const float u = s0 + (static_cast<float>(i) + 0.5f) / static_cast<float>(n) * (s1 - s0);
      Texel tx;
      ++local_steps;
      if (!fetch(s, l, px + ddx * u, py + ddy * u, tx)) {
        in_skin = false;
        continue;
      }
      const float f = b > a ? ((pz + ddz * u) - a) * inv_thick : 0.5f;
      const bool inside = f >= tx.dnear - kEps && f <= tx.dfar + kEps;
      const float cr = inside ? tx.tr : 1.0f, cg = inside ? tx.tg : 1.0f, cb = inside ? tx.tb : 1.0f;
      if (in_skin) {
        const bool solid = std::max(cr, std::max(cg, cb)) < 0.5f;
        if (solid && dxy * u <= l.skin) continue;  // still inside the lit skin of its own wall
        in_skin = false;
      }
      mr = std::min(mr, cr);
      mg = std::min(mg, cg);
      mb = std::min(mb, cb);
      if (mr + mg + mb <= 0.0f) break;
    }
    // Layer properties: strength and color of its shadow.
    const float k = clamp01(l.shadow_opacity);
    mr = 1.0f + (mr - 1.0f) * k;
    mg = 1.0f + (mg - 1.0f) * k;
    mb = 1.0f + (mb - 1.0f) * k;
    mr += (1.0f - mr) * l.shadow_tint.r;
    mg += (1.0f - mg) * l.shadow_tint.g;
    mb += (1.0f - mb) * l.shadow_tint.b;
    t.r *= mr;
    t.g *= mg;
    t.b *= mb;
    if (t.r + t.g + t.b <= 1e-5f) break;
  }
  if (steps) *steps += local_steps;
  return t;
}

namespace {

struct LightPrep {
  float nx, ny, nz;       // normalized travel direction (Spot, Directional)
  float cos_in, cos_out;  // Spot cone
  float reach;            // Directional: how far back to march
};

// cos via the Taylor series the engine uses elsewhere would pull in detmath; a spot
// cone only needs two constants per light, computed once, and this is view-only.
LightPrep prepare(const LayerStack& s, const Light& g) {
  LightPrep p{};
  const float len = std::sqrt(g.dx * g.dx + g.dy * g.dy + g.dz * g.dz);
  if (len > 0.0f) {
    p.nx = g.dx / len;
    p.ny = g.dy / len;
    p.nz = g.dz / len;
  }
  p.cos_in = std::cos(std::max(0.0f, g.cone));
  p.cos_out = std::cos(std::max(0.0f, g.cone) + std::max(1e-4f, g.cone_soft));
  float zmin = 0.0f, zmax = 0.0f;
  for (std::size_t i = 0; i < s.layers.size(); ++i) {
    const Layer& l = s.layers[i];
    zmin = i ? std::min(zmin, l.z - l.thickness) : l.z - l.thickness;
    zmax = i ? std::max(zmax, l.z + l.thickness) : l.z + l.thickness;
  }
  const float diag = std::sqrt((s.x1 - s.x0) * (s.x1 - s.x0) + (s.y1 - s.y0) * (s.y1 - s.y0));
  p.reach = 2.0f * diag + (zmax - zmin) + 1.0f;
  return p;
}

void light_rows(const LayerStack& s, int receiver, const Quality& q, const std::vector<LightPrep>& prep,
                const std::vector<std::pair<float, float>>& pattern, int row0, int row1, std::vector<float>& out,
                Stats& st) {
  const Layer& recv = s.layers[static_cast<std::size_t>(receiver)];
  const bool shadowed = receives(recv.shadows);
  const float inv_n = 1.0f / static_cast<float>(pattern.size());
  const float sx = (s.x1 - s.x0) / static_cast<float>(s.width), sy = (s.y1 - s.y0) / static_cast<float>(s.height);
  for (int j = row0; j < row1; ++j) {
    for (int i = 0; i < s.width; ++i) {
      const std::size_t pi = static_cast<std::size_t>(j) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(i);
      if (recv.albedo[pi * 4 + 3] <= 0.0f) continue;
      ++st.pixels;
      const float px = s.x0 + (static_cast<float>(i) + 0.5f) * sx, py = s.y1 - (static_cast<float>(j) + 0.5f) * sy;
      const float pz = recv.z;
      float er = 0.0f, eg = 0.0f, eb = 0.0f;
      for (std::size_t li = 0; li < s.lights.size(); ++li) {
        const Light& g = s.lights[li];
        if (!affects(g, receiver) || g.power <= 0.0f) continue;
        const LightPrep& lp = prep[li];
        const float size = std::max(0.0f, g.radius) * std::max(0.0f, recv.shadow_softness);
        // Brightness without shadows, from the center of the source.
        float e = 0.0f, lam = 1.0f;
        if (g.kind == LightKind::Directional) {
          e = g.power;
          lam = std::fabs(lp.nz);
        } else {
          const float dx = px - g.x, dy = py - g.y, dz = pz - g.z;
          const float d2 = dx * dx + dy * dy + dz * dz;
          const float r0 = std::max(g.radius, 0.05f);
          e = g.power / (d2 + r0 * r0);
          const float d = std::sqrt(d2);
          lam = d > kEps ? std::fabs(dz) / d : 1.0f;
          if (g.kind == LightKind::Spot) {
            const float c = d > kEps ? (dx * lp.nx + dy * lp.ny + dz * lp.nz) / d : 1.0f;
            e *= clamp01((c - lp.cos_out) / std::max(1e-5f, lp.cos_in - lp.cos_out));
          }
        }
        e *= 1.0f + (lam - 1.0f) * clamp01(recv.facing);
        if (e <= 1e-6f) continue;

        float tr = 1.0f, tg = 1.0f, tb = 1.0f;
        if (shadowed && g.casts_shadows) {
          tr = tg = tb = 0.0f;
          for (const auto& [u, v] : pattern) {
            float lx, ly, lz;
            if (g.kind == LightKind::Directional) {
              // Jitter the direction: `radius` is the tangent of the sun's angular radius.
              const float jx = lp.nx + u * size, jy = lp.ny + v * size, jz = lp.nz;
              lx = px - jx * lp.reach;
              ly = py - jy * lp.reach;
              lz = pz - jz * lp.reach;
            } else {
              lx = g.x + u * size;
              ly = g.y + v * size;
              lz = g.z;
            }
            const Rgb t = transmittance(s, receiver, px, py, pz, lx, ly, lz, q, &st.steps);
            ++st.rays;
            tr += t.r;
            tg += t.g;
            tb += t.b;
          }
          tr *= inv_n;
          tg *= inv_n;
          tb *= inv_n;
        }
        er += e * g.color.r * tr;
        eg += e * g.color.g * tg;
        eb += e * g.color.b * tb;
      }
      out[pi * 3] = er;
      out[pi * 3 + 1] = eg;
      out[pi * 3 + 2] = eb;
    }
  }
}

}  // namespace

std::vector<float> light_layer(const LayerStack& s, int receiver, const Quality& q, Stats* stats) {
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<float> out(static_cast<std::size_t>(s.width) * static_cast<std::size_t>(s.height) * 3, 0.0f);
  const Layer& recv = s.layers.at(static_cast<std::size_t>(receiver));
  Stats total;
  if (s.lighting && recv.lit && !s.lights.empty()) {
    std::vector<LightPrep> prep;
    for (const Light& g : s.lights) prep.push_back(prepare(s, g));
    const auto pattern = source_pattern(std::max(1, q.light_samples));
    const int threads = std::max(1, std::min(q.threads, s.height));
    std::vector<Stats> per(static_cast<std::size_t>(threads));
    if (threads == 1) {
      light_rows(s, receiver, q, prep, pattern, 0, s.height, out, per[0]);
    } else {
      // Rows are independent, so the image is the same for any thread count.
      std::vector<std::thread> pool;
      for (int t = 0; t < threads; ++t) {
        const int r0 = s.height * t / threads, r1 = s.height * (t + 1) / threads;
        pool.emplace_back([&, t, r0, r1] { light_rows(s, receiver, q, prep, pattern, r0, r1, out, per[static_cast<std::size_t>(t)]); });
      }
      for (std::thread& th : pool) th.join();
    }
    for (const Stats& p : per) {
      total.pixels += p.pixels;
      total.rays += p.rays;
      total.steps += p.steps;
    }
  }
  if (stats) {
    stats->pixels += total.pixels;
    stats->rays += total.rays;
    stats->steps += total.steps;
    stats->ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  }
  return out;
}

std::vector<std::uint8_t> render(const LayerStack& s, const Quality& q, Stats* stats) {
  const auto t0 = std::chrono::steady_clock::now();
  const std::size_t n = static_cast<std::size_t>(s.width) * static_cast<std::size_t>(s.height);
  std::vector<float> frame(n * 3, 0.0f);
  std::vector<int> order(s.layers.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
    return s.layers[static_cast<std::size_t>(a)].z > s.layers[static_cast<std::size_t>(b)].z;  // far first
  });
  Stats inner;
  for (int li : order) {
    const Layer& l = s.layers[static_cast<std::size_t>(li)];
    const bool lit = s.lighting && l.lit;
    std::vector<float> irr;
    if (lit) irr = light_layer(s, li, q, &inner);
    for (std::size_t i = 0; i < n; ++i) {
      const float a = l.albedo[i * 4 + 3];
      if (a <= 0.0f) continue;
      float r = l.albedo[i * 4], g = l.albedo[i * 4 + 1], b = l.albedo[i * 4 + 2];
      if (lit) {
        r *= s.ambient.r + irr[i * 3];
        g *= s.ambient.g + irr[i * 3 + 1];
        b *= s.ambient.b + irr[i * 3 + 2];
      }
      frame[i * 3] = frame[i * 3] * (1.0f - a) + r * a;
      frame[i * 3 + 1] = frame[i * 3 + 1] * (1.0f - a) + g * a;
      frame[i * 3 + 2] = frame[i * 3 + 2] * (1.0f - a) + b * a;
    }
  }
  // Linear -> sRGB through a table (built once; view only).
  static const std::vector<std::uint8_t> lut = [] {
    std::vector<std::uint8_t> t(4096);
    for (int i = 0; i < 4096; ++i) {
      const double v = static_cast<double>(i) / 4095.0;
      const double srgb = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
      t[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(srgb * 255.0 + 0.5);
    }
    return t;
  }();
  std::vector<std::uint8_t> out(n * 4);
  for (std::size_t i = 0; i < n; ++i) {
    for (int c = 0; c < 3; ++c) {
      const float v = clamp01(frame[i * 3 + static_cast<std::size_t>(c)]);
      out[i * 4 + static_cast<std::size_t>(c)] = lut[static_cast<std::size_t>(v * 4095.0f + 0.5f)];
    }
    out[i * 4 + 3] = 255;
  }
  if (stats) {
    stats->pixels += inner.pixels;
    stats->rays += inner.rays;
    stats->steps += inner.steps;
    stats->ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  }
  return out;
}

std::uint64_t hash_bytes(const std::vector<std::uint8_t>& bytes) {
  std::uint64_t h = 1469598103934665603ull;
  for (std::uint8_t b : bytes) {
    h ^= b;
    h *= 1099511628211ull;
  }
  return h;
}

namespace {

std::uint32_t crc32(const std::uint8_t* p, std::size_t n, std::uint32_t crc = 0) {
  static const std::vector<std::uint32_t> table = [] {
    std::vector<std::uint32_t> t(256);
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

void be32(std::vector<std::uint8_t>& v, std::uint32_t x) {
  for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::uint8_t>(x >> s));
}

void chunk(std::vector<std::uint8_t>& file, const char* type, const std::vector<std::uint8_t>& data) {
  be32(file, static_cast<std::uint32_t>(data.size()));
  std::vector<std::uint8_t> body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  file.insert(file.end(), body.begin(), body.end());
  be32(file, crc32(body.data(), body.size()));
}

}  // namespace

bool write_png(const std::string& path, const std::vector<std::uint8_t>& rgba, int width, int height,
               std::string& error) {
  if (width < 1 || height < 1 || rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
    error = "write_png: buffer size does not match width*height*4";
    return false;
  }
  // Raw scanlines (filter 0), wrapped in zlib "stored" blocks: no compressor needed.
  std::vector<std::uint8_t> raw;
  raw.reserve(rgba.size() + static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);
    const std::size_t row = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4;
    raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(row),
               rgba.begin() + static_cast<std::ptrdiff_t>(row + static_cast<std::size_t>(width) * 4));
  }
  std::vector<std::uint8_t> z{0x78, 0x01};
  std::uint32_t a = 1, b = 0;
  for (std::uint8_t v : raw) {
    a = (a + v) % 65521u;
    b = (b + a) % 65521u;
  }
  for (std::size_t pos = 0; pos < raw.size();) {
    const std::size_t len = std::min<std::size_t>(65535, raw.size() - pos);
    z.push_back(pos + len == raw.size() ? 1 : 0);
    z.push_back(static_cast<std::uint8_t>(len & 0xFF));
    z.push_back(static_cast<std::uint8_t>(len >> 8));
    z.push_back(static_cast<std::uint8_t>(~len & 0xFF));
    z.push_back(static_cast<std::uint8_t>((~len >> 8) & 0xFF));
    z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos), raw.begin() + static_cast<std::ptrdiff_t>(pos + len));
    pos += len;
  }
  be32(z, (b << 16) | a);

  std::vector<std::uint8_t> file{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> ihdr;
  be32(ihdr, static_cast<std::uint32_t>(width));
  be32(ihdr, static_cast<std::uint32_t>(height));
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8 bit, RGBA
  chunk(file, "IHDR", ihdr);
  chunk(file, "IDAT", z);
  chunk(file, "IEND", {});
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    error = "write_png: cannot open '" + path + "'";
    return false;
  }
  const bool ok = std::fwrite(file.data(), 1, file.size(), f) == file.size();
  std::fclose(f);
  if (!ok) error = "write_png: short write to '" + path + "'";
  return ok;
}

LayerStack demo_building(int scale) {
  LayerStack s;
  s.width = 160 * std::max(1, scale);
  s.height = 90 * std::max(1, scale);
  s.x0 = -8.0f;
  s.x1 = 8.0f;
  s.y0 = -1.0f;
  s.y1 = 8.0f;
  s.ambient = {0.035f, 0.04f, 0.06f};

  // Far to near. Priorities in the owner's words: 3 = back wall, 2 = the cut walls, 1 = foreground.
  const int backdrop = s.add_layer("Backdrop", 6.0f, 0.0f);
  s.layers[static_cast<std::size_t>(backdrop)].shadows = ShadowMode::Receive;
  fill_rect(s, backdrop, -8, -1, 8, 8, {0.30f, 0.36f, 0.50f});

  const int back = s.add_layer("BackWall", 2.0f, 0.1f);
  fill_rect(s, back, -3.0f, 0.0f, 3.0f, 4.0f, {0.78f, 0.70f, 0.58f});

  const int walls = s.add_layer("Walls", 1.0f, 1.0f);  // the slab the room is cut through
  const Rgb stone{0.42f, 0.40f, 0.38f};
  fill_rect(s, walls, -8.0f, -1.0f, 8.0f, 0.0f, {0.30f, 0.27f, 0.23f});  // ground and floor
  fill_rect(s, walls, -3.4f, 4.0f, 3.4f, 4.4f, stone);                   // ceiling
  fill_rect(s, walls, -3.4f, 0.0f, -3.0f, 4.0f, stone);                  // left wall
  fill_rect(s, walls, 3.0f, 0.0f, 3.4f, 4.0f, stone);                    // right wall
  cut_rect(s, walls, 3.0f, 1.5f, 3.4f, 2.8f);                            // the window opening
  fill_rect(s, walls, 3.15f, 1.5f, 3.25f, 2.8f, {0.6f, 0.8f, 1.0f}, {0.70f, 0.86f, 1.0f}, 0.35f);  // glass pane
  fill_rect(s, walls, -1.8f, 0.0f, -0.6f, 0.8f, {0.45f, 0.28f, 0.16f});  // table
  fill_rect(s, walls, 5.6f, 0.0f, 5.85f, 2.4f, {0.25f, 0.17f, 0.10f});   // tree trunk outside
  fill_circle(s, walls, 5.7f, 3.1f, 1.0f, {0.16f, 0.36f, 0.14f});        // crown

  const int front = s.add_layer("Front", 0.0f, 0.0f);
  s.layers[static_cast<std::size_t>(front)].shadows = ShadowMode::Cast;
  fill_rect(s, front, -6.4f, 0.0f, -5.6f, 2.6f, {0.10f, 0.10f, 0.12f});  // a post in front of everything
  fill_rect(s, front, -6.9f, 2.6f, -5.1f, 2.9f, {0.10f, 0.10f, 0.12f});

  Light lamp;  // inside the room, in the plane of the cut walls
  lamp.x = 0.6f;
  lamp.y = 3.3f;
  lamp.z = 1.0f;
  lamp.color = {1.0f, 0.82f, 0.55f};
  lamp.power = 7.0f;
  lamp.radius = 0.12f;
  s.lights.push_back(lamp);

  Light sun;  // low, from the upper right, coming from the camera side into the scene
  sun.kind = LightKind::Directional;
  sun.dx = -0.55f;
  sun.dy = -0.45f;
  sun.dz = 0.70f;
  sun.color = {0.75f, 0.85f, 1.0f};
  sun.power = 0.55f;
  sun.radius = 0.02f;
  s.lights.push_back(sun);

  Light street;  // a lamp of the light layer: hangs between the foreground and the walls
  street.x = -6.0f;
  street.y = 4.2f;
  street.z = 0.5f;
  street.color = {0.6f, 1.0f, 0.75f};
  street.power = 2.5f;
  street.radius = 0.2f;
  s.lights.push_back(street);
  return s;
}

}  // namespace d3::light2p
