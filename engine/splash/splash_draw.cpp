// The splash styles as pure functions of time. See splash_draw.h.
//
// Units: screen pixels, Y down. Sizes follow the prototype's container units: u = 1% of
// the stage width (clamped to a 16:9 box, so portrait phones keep the proportions).
// Timings and easing curves are the prototype's (prototypes/splash/index.html); only the
// moment of the fade-out is earlier so that a splash lasts about 4 s.
#include "splash/splash_draw.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "core/log.h"
#include "core/rng.h"
#include "text/font.h"

namespace d3::splash {

namespace {

// ---------- easing (CSS cubic-bezier) and keyframes ----------
struct Bez {
  double x1, y1, x2, y2;
};
constexpr Bez kEase{0.2, 0.7, 0.1, 1.0};      // the prototype's default EASE
constexpr Bez kRise{0.6, 0.0, 0.15, 1.0};     // lockup rise
constexpr Bez kOutro{0.45, 0.0, 0.3, 1.0};    // fade-out
constexpr Bez kDrop{0.3, 0.6, 0.2, 1.0};      // OLED drop
constexpr Bez kCurtain{0.45, 0.0, 0.25, 1.0}; // OLED curtain
constexpr Bez kInOut{0.42, 0.0, 0.58, 1.0};   // CSS ease-in-out

double bez_coord(double a, double b, double s) {  // one axis of the curve (0,0) a b (1,1)
  const double r = 1.0 - s;
  return 3.0 * r * r * s * a + 3.0 * r * s * s * b + s * s * s;
}

double bez(const Bez& e, double x) {
  if (x <= 0.0) return 0.0;
  if (x >= 1.0) return 1.0;
  double lo = 0.0, hi = 1.0, s = x;
  for (int i = 0; i < 48; ++i) {  // bisection: x(s) is monotonic for 0 <= x1, x2 <= 1
    s = 0.5 * (lo + hi);
    if (bez_coord(e.x1, e.x2, s) < x) lo = s;
    else hi = s;
  }
  return bez_coord(e.y1, e.y2, s);
}

double prog(double t, double at, double dur) { return std::clamp((t - at) / dur, 0.0, 1.0); }
float anim(double t, double at, double dur, const Bez& e = kEase) { return float(bez(e, prog(t, at, dur))); }
float lerp(float a, float b, float p) { return a + (b - a) * p; }
float smooth01(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3.0f - 2.0f * x);
}

// Piecewise-linear keyframes (offset, value), offsets ascending from 0 to 1.
struct Key {
  float at, v;
};
float keys(float p, std::initializer_list<Key> k) {
  const Key* a = k.begin();
  if (p <= a->at) return a->v;
  for (const Key* b = a + 1; b != k.end(); a = b, ++b)
    if (p <= b->at) return lerp(a->v, b->v, (p - a->at) / std::max(1e-6f, b->at - a->at));
  return (k.end() - 1)->v;
}

vec4 rgba(vec3 c, float a) { return {c.x, c.y, c.z, a}; }
vec3 mix3(vec3 a, vec3 b, float t) { return {lerp(a.x, b.x, t), lerp(a.y, b.y, t), lerp(a.z, b.z, t)}; }

// ---------- metrics and layout ----------
constexpr float kMadeEm = 1.15f, kWordEm = 9.5f, kSubEm = 1.75f, kDemoEm = 1.2f, kGap = 1.3f;
constexpr float kLineW = 20.0f, kLineH = 0.12f;
constexpr float kMadeTrack = 0.55f, kWordTrack = 0.03f, kSubTrack = 0.32f, kDemoTrack = 0.4f;
constexpr float kBlur10 = 0.9f;  // the prototype's blur(10px) on a ~1100 px stage, in u

struct Fonts {
  const text::FontAtlas* word = nullptr;
  std::string word_key;
  const text::FontAtlas* ui = nullptr;
  std::string ui_key;
};

struct Metrics {
  float W = 0, H = 0, u = 0;
  float made, word, sub, demo, gap, line_w, line_h;
};

Metrics metrics(const Settings& s, int width, int height) {
  Metrics m;
  m.W = float(width);
  m.H = float(height);
  m.u = std::min(m.W, m.H * 16.0f / 9.0f) / 100.0f;
  m.made = kMadeEm * m.u;
  m.word = kWordEm * m.u * std::clamp(s.scale, 0.6f, 1.4f);
  m.sub = kSubEm * m.u;
  m.demo = kDemoEm * m.u;
  m.gap = kGap * m.u;
  m.line_w = kLineW * m.u;
  m.line_h = std::max(1.0f, kLineH * m.u);
  return m;
}

enum class Part { Made, Word, Line, Sub };
struct Item {
  Part part;
  float top, h;  // relative to the lockup top
};
struct Layout {
  std::vector<Item> items;
  float total = 0;     // lockup height
  float top = 0;       // lockup top on screen (before the rise offset)
  float rise_off = 0;  // the lockup starts this much lower so MADE WITH + KINEX are centred
  float word_top = 0, word_h = 0;
};

Layout layout(const Settings& s, const Metrics& m) {
  Layout L;
  float y = 0;
  const auto add = [&](Part p, float h) {
    if (!L.items.empty()) y += m.gap;
    L.items.push_back({p, y, h});
    if (p == Part::Word) {
      L.word_top = y;
      L.word_h = h;
    }
    y += h;
  };
  if (s.made_with) add(Part::Made, m.made);
  add(Part::Word, m.word);
  if (s.line) add(Part::Line, m.line_h);
  if (!s.subtitle.empty()) add(Part::Sub, m.sub);
  L.total = y;
  L.top = 0.5f * (m.H - L.total);
  L.rise_off = 0.5f * (L.total - (L.word_top + L.word_h));
  return L;
}

// ---------- text ----------
struct Glyph {
  float x0, y0, x1, y1, u0, v0, u1, v1;
};
struct TextLine {
  std::vector<Glyph> g;  // local: x centred on 0, y from the top of the line box (line-height 1)
  float width = 0, size = 0;
  float ink_x0 = 0, ink_x1 = 0, ink_y0 = 0, ink_y1 = 0;
};

TextLine layout_line(const text::FontAtlas& f, std::string_view utf8, float size, float tracking_em) {
  TextLine L;
  L.size = size;
  const float k = size / text::FontAtlas::kBasePx;
  const float track = tracking_em * size;
  float pen = 0;
  const text::Glyph* prev = nullptr;
  const std::vector<int> cps = text::utf8_decode(utf8, 256);
  for (int cp : cps) {
    const text::Glyph& g = f.glyph_or_fallback(cp);
    if (prev) pen += f.kern(*prev, g) * k;
    if (g.visible()) L.g.push_back({pen + g.x0 * k, g.y0 * k, pen + g.x1 * k, g.y1 * k, g.u0, g.v0, g.u1, g.v1});
    pen += g.advance * k + track;
    prev = &g;
  }
  L.width = cps.empty() ? 0.0f : pen - track;
  // CSS line box of height `size`: the content area (ascent + descent) is centred in it.
  const float baseline = 0.5f * (size - (f.ascent() - f.descent()) * k) + f.ascent() * k;
  const float pad = float(text::FontAtlas::kPaddingPx) * k;
  L.ink_x0 = L.ink_y0 = 1e30f;
  L.ink_x1 = L.ink_y1 = -1e30f;
  for (Glyph& q : L.g) {
    q.x0 -= 0.5f * L.width;
    q.x1 -= 0.5f * L.width;
    q.y0 += baseline;
    q.y1 += baseline;
    L.ink_x0 = std::min(L.ink_x0, q.x0 + pad);
    L.ink_x1 = std::max(L.ink_x1, q.x1 - pad);
    L.ink_y0 = std::min(L.ink_y0, q.y0 + pad);
    L.ink_y1 = std::max(L.ink_y1, q.y1 - pad);
  }
  if (L.g.empty()) L.ink_x0 = L.ink_x1 = L.ink_y0 = L.ink_y1 = 0;
  return L;
}

// One element's animated state (CSS transform/opacity/filter/clip-path of the prototype).
struct El {
  float alpha = 1, dx = 0, dy = 0, scale = 1, soft_px = 0;
  float clip_bottom = 0;  // clip-path: inset(0 0 X 0), fraction of the element box hidden at the bottom
  float sx = 1;           // scaleX (the line)
  float track = -1;       // letter-spacing override (em); < 0 = the element's own
};
struct Lock {
  float dy = 0, alpha = 1;
  El made, word, line, sub;
};

// Where quads go: colours are replaced by the ghost colour in trail layers.
struct Out {
  std::vector<SpriteDraw>* ui = nullptr;
  float master = 1;
  bool ghost = false;
  vec3 ghost_color{};
  float ghost_alpha = 1;
  std::size_t count = 0;

  vec4 tint(vec4 c) const {
    if (ghost) c = {ghost_color.x, ghost_color.y, ghost_color.z, c.w * ghost_alpha};
    c.w *= master;
    return c;
  }
  void push(SpriteDraw&& s) {
    if (s.color.w <= 0.0005f) return;
    ui->push_back(std::move(s));
    ++count;
  }
  void rect(float cx, float cy, float w, float h, vec4 c, Blend2D blend = Blend2D::Alpha) {
    if (w <= 0 || h <= 0) return;
    SpriteDraw s;
    s.pos = {cx, cy};
    s.size = {w, h};
    s.color = tint(c);
    s.blend = blend;
    push(std::move(s));
  }
  // A text line: centre x, line-box top y, animated by `e` (scale about the box centre).
  void text(const TextLine& L, const std::string& key, float cx, float top, const El& e, vec4 color, float bold) {
    const vec4 c = tint({color.x, color.y, color.z, color.w * e.alpha});
    if (c.w <= 0.0005f) return;
    const float clip_y1 = L.size * (1.0f - std::clamp(e.clip_bottom, 0.0f, 1.0f));
    const float soft = std::min(0.4f, e.soft_px / std::max(1e-3f, L.size * e.scale / 4.0f));
    const float mid = 0.5f * L.size;
    for (const Glyph& q : L.g) {
      float y0 = q.y0, y1 = q.y1, v0 = q.v0, v1 = q.v1;
      if (y0 >= clip_y1) continue;
      if (y1 > clip_y1) {
        v1 = v0 + (v1 - v0) * (clip_y1 - y0) / (y1 - y0);
        y1 = clip_y1;
      }
      const float x0 = cx + e.dx + q.x0 * e.scale, x1 = cx + e.dx + q.x1 * e.scale;
      const float sy0 = top + e.dy + mid + (y0 - mid) * e.scale, sy1 = top + e.dy + mid + (y1 - mid) * e.scale;
      SpriteDraw s;
      s.pos = {0.5f * (x0 + x1), 0.5f * (sy0 + sy1)};
      s.size = {x1 - x0, sy1 - sy0};
      s.uv = {q.u0, v0, q.u1, v1};
      s.image = key;
      s.sdf = true;
      s.sdf_bold = bold;
      s.sdf_soft = soft;
      s.color = c;
      push(std::move(s));
    }
  }
};

// ---------- the scene of one frame ----------
struct Ctx {
  const Settings& s;
  Colors col;
  Metrics m;
  Layout L;
  Fonts f;
  float word_bold = 0;
  double outro = 0, dur = 0, hit = 0;
};

constexpr float kSmallBold = 0.03f;  // MADE WITH / subtitle: the prototype's weight 400-500 mono

// A trail ghost that sits exactly where the text is would only tint its antialiased edges:
// ghosts show in proportion to how far (in px, or in opacity) they are from the live text.
float ghost_visibility(const El& g, float g_lock_dy, float g_lock_a, const El& m, float m_lock_dy, float m_lock_a,
                       float h) {
  const float d = std::abs((g.dy + g_lock_dy) - (m.dy + m_lock_dy)) + std::abs(g.dx - m.dx) +
                  std::abs(g.clip_bottom - m.clip_bottom) * h + std::abs(g.scale - m.scale) * h +
                  std::abs(g.sx - m.sx) * h * 4.0f + std::abs(g.alpha * g_lock_a - m.alpha * m_lock_a) * h;
  return std::clamp(d / 2.0f, 0.0f, 1.0f);
}

// ref: the live lockup when `k` is a trail ghost (see ghost_visibility).
void draw_lockup(Out& o, const Ctx& c, const Lock& k, vec3 word_color, const Lock* ref = nullptr) {
  const float cx = 0.5f * c.m.W;
  const float top = c.L.top + k.dy;
  const auto vis = [&](const El& g, const El Lock::*member, float h) {
    return ref ? ghost_visibility(g, k.dy, k.alpha, ref->*member, ref->dy, ref->alpha, h) : 1.0f;
  };
  for (const Item& it : c.L.items) {
    const float y = top + it.top;
    switch (it.part) {
      case Part::Made: {
        El e = k.made;
        e.alpha *= k.alpha * vis(k.made, &Lock::made, it.h);
        const TextLine t = layout_line(*c.f.ui, "MADE WITH", c.m.made, e.track >= 0 ? e.track : kMadeTrack);
        o.text(t, c.f.ui_key, cx, y, e, rgba(c.col.sub, 1), kSmallBold);
        break;
      }
      case Part::Word: {
        El e = k.word;
        e.alpha *= k.alpha * vis(k.word, &Lock::word, it.h);
        const TextLine t = layout_line(*c.f.word, "KINEX", c.m.word, kWordTrack);
        o.text(t, c.f.word_key, cx, y, e, rgba(word_color, 1), c.word_bold);
        break;
      }
      case Part::Line: {
        const El& e = k.line;
        o.rect(cx + e.dx, y + e.dy + 0.5f * it.h, c.m.line_w * e.sx, it.h,
               rgba(c.col.line, e.alpha * k.alpha * vis(k.line, &Lock::line, it.h)));
        break;
      }
      case Part::Sub: {
        El e = k.sub;
        e.alpha *= k.alpha * vis(k.sub, &Lock::sub, it.h);
        const TextLine t = layout_line(*c.f.ui, c.s.subtitle, c.m.sub, e.track >= 0 ? e.track : kSubTrack);
        o.text(t, c.f.ui_key, cx, y, e, rgba(c.col.sub, 1), kSmallBold);
        break;
      }
    }
  }
}

float outro_alpha(const Ctx& c, double t) { return 1.0f - anim(t, c.outro, kOutroFade, kOutro); }
void rise(const Ctx& c, Lock& k, double t, double at, double dur) {
  k.dy = c.L.rise_off * (1.0f - anim(t, at, dur, kRise));
}
void line_in(El& e, double t, double at, double dur = 0.6) {
  const float p = anim(t, at, dur);
  e.alpha = p;
  e.sx = p;
}

// «Подъём»
Lock eval_rise(const Ctx& c, double t) {
  Lock k;
  float p = anim(t, 0.0, 0.5);
  k.made.alpha = p;
  k.made.dy = (1 - p) * 0.8f * c.m.made;
  p = anim(t, 0.12, 0.7);
  k.word.alpha = p;
  k.word.soft_px = (1 - p) * kBlur10 * c.m.u;
  k.word.scale = lerp(1.04f, 1.0f, p);
  rise(c, k, t, 0.65, 0.8);
  line_in(k.line, t, 1.0, 0.7);
  p = anim(t, 1.15, 0.8);
  k.sub.alpha = p;
  k.sub.dy = -(1 - p) * 0.5f * c.m.sub;
  k.sub.track = lerp(0.6f, kSubTrack, p);
  k.alpha = outro_alpha(c, t);
  return k;
}

// «OLED-след»: the text drops in from above, revealed top-down.
void drop(El& e, const Ctx& c, double t, float dist_u, double dur, double at) {
  const float p = anim(t, at, dur, kDrop);
  const float d = dist_u * c.m.u;
  e.dy = keys(p, {{0, -d}, {0.4f, -0.35f * d}, {1, 0}});
  e.clip_bottom = keys(p, {{0, 1}, {0.4f, 0.3f}, {1, 0}});
  e.alpha = keys(p, {{0, 0}, {0.4f, 1}, {1, 1}});
}
Lock eval_oled(const Ctx& c, double t) {
  Lock k;
  drop(k.made, c, t, 7, 0.75, 0.15);
  drop(k.word, c, t, 12, 0.9, 0.45);
  rise(c, k, t, 1.5, 0.75);
  line_in(k.line, t, 1.85);
  drop(k.sub, c, t, 4, 0.65, 1.95);
  k.alpha = outro_alpha(c, t);
  return k;
}

// «Сборка» (the lockup part; the particles are drawn by draw_particles).
constexpr double kPartDur = 1.2, kPartDelay = 0.45, kPartFadeAt = 1.6, kPartFade = 0.35;
Lock eval_assemble(const Ctx& c, double t) {
  Lock k;
  k.made.alpha = anim(t, 0.3, 0.5);
  k.word.alpha = anim(t, 1.5, 0.4);
  rise(c, k, t, 1.85, 0.7);
  line_in(k.line, t, 2.1);
  const float p = anim(t, 2.2, 0.6);
  k.sub.alpha = p;
  k.sub.dy = -(1 - p) * 0.5f * c.m.sub;
  k.alpha = outro_alpha(c, t);
  return k;
}

// «Призма»: steel KINEX lit by the light; small text fades in, then the usual rise.
Lock eval_prism(const Ctx& c, double t) {
  Lock k;
  float p = anim(t, 0.2, 1.0);
  k.word.alpha = p;
  k.made.alpha = anim(t, 0.5, 0.6);
  rise(c, k, t, 1.35, 0.8);
  line_in(k.line, t, 1.7, 0.7);
  p = anim(t, 1.85, 0.8);
  k.sub.alpha = p;
  k.sub.dy = -(1 - p) * 0.5f * c.m.sub;
  k.sub.track = lerp(0.6f, kSubTrack, p);
  k.alpha = outro_alpha(c, t);
  return k;
}

Lock eval_lock(const Ctx& c, double t) {
  if (c.s.style == "oled") return eval_oled(c, t);
  if (c.s.style == "assemble") return eval_assemble(c, t);
  if (c.s.style == "prism") return eval_prism(c, t);
  return eval_rise(c, t);
}

// ---------- «Сборка»: particles ----------
struct Particle {
  float sx, sy, tx, ty, d, s;  // start, target (px), delay (s), square size (px)
};

std::vector<Particle> make_particles(const Ctx& c) {
  std::vector<Particle> out;
  const TextLine t = layout_line(*c.f.word, "KINEX", c.m.word, kWordTrack);
  const float cx = 0.5f * c.m.W;
  const float top = c.L.top + c.L.rise_off + c.L.word_top;  // the word before the rise
  const text::FontAtlas& f = *c.f.word;
  const std::vector<std::uint8_t>& A = f.alpha();
  const int AW = f.width(), AH = f.height();
  const float edge = 255.0f * (0.5f - c.word_bold);
  const auto inside = [&](float x, float y) {
    for (const Glyph& q : t.g) {
      const float gx0 = cx + q.x0, gx1 = cx + q.x1, gy0 = top + q.y0, gy1 = top + q.y1;
      if (x < gx0 || x >= gx1 || y < gy0 || y >= gy1) continue;
      const float u = q.u0 + (q.u1 - q.u0) * (x - gx0) / (gx1 - gx0);
      const float v = q.v0 + (q.v1 - q.v0) * (y - gy0) / (gy1 - gy0);
      const int ix = std::clamp(int(u * float(AW)), 0, AW - 1), iy = std::clamp(int(v * float(AH)), 0, AH - 1);
      if (float(A[std::size_t(iy) * std::size_t(AW) + std::size_t(ix)]) > edge) return true;
    }
    return false;
  };
  const float bx0 = cx + t.ink_x0 - 4, bx1 = cx + t.ink_x1 + 4, by0 = top + t.ink_y0 - 4, by1 = top + t.ink_y1 + 4;
  // The prototype samples device pixels every max(2, W/300) px and keeps at most 4500 points.
  float step = std::max(2.0f, std::round(c.m.W / 300.0f));
  std::vector<std::pair<float, float>> pts;
  for (int pass = 0; pass < 8; ++pass) {
    pts.clear();
    for (float y = std::floor(by0 / step) * step + step / 2; y < by1; y += step)
      for (float x = std::floor(bx0 / step) * step + step / 2; x < bx1; x += step)
        if (inside(x, y)) pts.push_back({x, y});
    if (pts.size() <= 4500) break;
    step = std::round(step * 1.3f) + 1;
  }
  Rng rng(0x4B494E4558ull);  // "KINEX": the same particles on every run
  const float W = c.m.W, H = c.m.H, margin = 2.7f * c.m.u;
  out.reserve(pts.size());
  for (const auto& [tx, ty] : pts) {
    const float r0 = rng.next_float();
    const int e = r0 < 0.7f ? (tx < W / 2 ? 0 : 1) : 2 + int(rng.next_float() * 2.0f);
    const float r1 = rng.next_float(), r2 = rng.next_float();
    const float sx = e == 0 ? -margin - r1 * W * 0.15f : e == 1 ? W + margin + r1 * W * 0.15f : r1 * W;
    const float sy = e == 2 ? -margin - r2 * H * 0.2f : e == 3 ? H + margin + r2 * H * 0.2f : r2 * H;
    out.push_back({sx, sy, tx, ty, rng.next_float() * float(kPartDelay), std::max(1.0f, step * 0.85f)});
  }
  return out;
}

void draw_particles(Out& o, const Ctx& c, const std::vector<Particle>& P, double t) {
  const float fade = 1.0f - anim(t, kPartFadeAt, kPartFade);
  if (fade <= 0.0f) return;
  const float swirl = 2.7f * c.m.u;
  const vec4 col = rgba(c.col.fg, fade);
  for (const Particle& p : P) {
    const float k = float(std::clamp((t - double(p.d)) / kPartDur, 0.0, 1.0));
    const float e = 1.0f - std::pow(1.0f - k, 4.0f);
    const float sw = (1.0f - e) * swirl;
    const float ph = p.d * 1000.0f;  // the prototype's phase is the delay in ms
    const float x = p.sx + (p.tx - p.sx) * e + std::sin(e * 5.0f + ph) * sw;
    const float y = p.sy + (p.ty - p.sy) * e + std::cos(e * 5.0f + ph) * sw;
    if (x < -p.s || y < -p.s || x > c.m.W + p.s || y > c.m.H + p.s) continue;
    o.rect(x, y, p.s, p.s, col);
  }
}

// ---------- «OLED-след»: the curtain ----------
void draw_curtain(Out& o, const Ctx& c, double t) {
  const float p = anim(t, 0.0, 1.5, kCurtain);
  const float ty = keys(p, {{0, -1.0f}, {0.85f, 1.6f}, {1, 1.7f}});
  const float op = keys(p, {{0, 1}, {0.85f, 1}, {1, 0}});
  if (op <= 0) return;
  const float h = 0.45f * c.m.H, top = ty * h;
  const float a85 = c.col.light_bg ? 0.22f : 0.45f, a100 = c.col.light_bg ? 0.55f : 0.85f;
  constexpr int kStrips = 48;  // linear-gradient(transparent, glow2 85%, glow 100%)
  for (int i = 0; i < kStrips; ++i) {
    const float y = (float(i) + 0.5f) / float(kStrips);
    const float a = y < 0.85f ? a85 * y / 0.85f : lerp(a85, a100, (y - 0.85f) / 0.15f);
    o.rect(0.5f * c.m.W, top + y * h, c.m.W, h / float(kStrips), rgba(c.col.acc, a * op));
  }
}

// ---------- the demo-game line ----------
bool draw_demo(Out& o, const Ctx& c, double t) {
  const float in = anim(t, c.hit + 0.7, 0.9);
  const float out = anim(t, c.outro, kOutroFade, kOutro);  // with the lockup
  const float a = in * (1.0f - out);
  if (a <= 0.0005f) return false;
  const TextLine L = layout_line(*c.f.ui, "KINEX: DEMONSTRATION GAME", c.m.demo, lerp(0.8f, kDemoTrack, in));
  El e;
  e.alpha = a;
  o.text(L, c.f.ui_key, 0.5f * c.m.W, c.m.H * (1.0f - 0.065f) - c.m.demo, e, rgba(c.col.sub, 1), kSmallBold);
  return true;
}

// ---------- «Призма»: the light ----------
struct PrismGeom {
  vec2 pc;          // prism centre (world m)
  float side, rot;  // side (m), rotation (rad)
  vec2 target;      // where the beam hits the left face
  float a_in;       // beam angle (rad)
  float dist, width;
};

// World (m, Y up, view 9 m tall centred on 0) <-> screen px.
struct WorldMap {
  float W, H, k;  // k = m per px
  vec2 to_world(float x, float y) const { return {(x - 0.5f * W) * k, (0.5f * H - y) * k}; }
  vec2 to_px(vec2 w) const { return {w.x / k + 0.5f * W, 0.5f * H - w.y / k}; }
};

PrismGeom prism_geom(const Ctx& c, const Lock& k, const WorldMap& wm, double t) {
  // The d3graphics2d "prism" splash clip, scaled to where this KINEX is: a flint-like prism
  // left of the word near minimum deviation; the beam rises slowly, so the fan sweeps the word.
  // Sized by the word's cap height like the clip (prism side ~1.3x the letters), its right
  // corner just left of the K; the beam comes from far off-screen.
  const TextLine L = layout_line(*c.f.word, "KINEX", c.m.word, kWordTrack);
  const float cx = 0.5f * c.m.W, top = c.L.top + k.dy + c.L.word_top;
  const vec2 a = wm.to_world(cx + L.ink_x0, top + L.ink_y1), b = wm.to_world(cx + L.ink_x1, top + L.ink_y0);
  const float cap = std::max(0.2f, b.y - a.y);
  const vec2 wc{0.5f * (a.x + b.x), 0.5f * (a.y + b.y)};
  PrismGeom g;
  g.side = 1.35f * cap;
  g.rot = 18.0f * 3.14159265f / 180.0f;
  const float r = g.side / std::sqrt(3.0f);
  const float right = std::cos(g.rot + 3.14159265f * 0.5f + 2.0f * 2.0f * 3.14159265f / 3.0f) * r;  // corner at 348 deg
  g.pc = {a.x - 0.3f * g.side - right, wc.y + 0.06f * g.side};
  const vec2 apex{g.pc.x - std::sin(g.rot) * r, g.pc.y + std::cos(g.rot) * r};
  const float al = g.rot + 210.0f * 3.14159265f / 180.0f;
  const vec2 left{g.pc.x + std::cos(al) * r, g.pc.y + std::sin(al) * r};
  g.target = {apex.x * 0.42f + left.x * 0.58f, apex.y * 0.42f + left.y * 0.58f};
  const float u = 0.5f - 0.5f * std::cos(3.14159265f * float(prog(t, 0.0, 3.6)));  // ease-in-out, still moving
  g.a_in = (38.0f + 10.0f * u) * 3.14159265f / 180.0f;
  g.dist = 18.0f;
  g.width = 0.55f * g.side;
  return g;
}

std::vector<vec2> prism_pts(const PrismGeom& g) {
  std::vector<vec2> p;
  const float r = g.side / std::sqrt(3.0f);
  for (int i = 0; i < 3; ++i) {
    const float a = g.rot + 3.14159265f * 0.5f + float(i) * 2.0f * 3.14159265f / 3.0f;
    p.push_back({g.pc.x + std::cos(a) * r, g.pc.y + std::sin(a) * r});
  }
  return p;
}

// Light brightness over time: fades in with the beam, out with the splash.
float prism_light(const Ctx& c, double t) { return smooth01(float(t / 0.7)) * outro_alpha(c, t); }

void draw_prism_body(Out& o, const PrismGeom& g, const WorldMap& wm, float a) {
  // The glass itself: a faint fill and bright thin edges (the light shows the rest).
  const std::vector<vec2> p = prism_pts(g);
  for (int i = 0; i < 3; ++i) {
    const vec2 s = wm.to_px(p[std::size_t(i)]), e = wm.to_px(p[std::size_t((i + 1) % 3)]);
    const float dx = e.x - s.x, dy = e.y - s.y, len = std::sqrt(dx * dx + dy * dy);
    SpriteDraw d;
    d.pos = {0.5f * (s.x + e.x), 0.5f * (s.y + e.y)};
    d.size = {len, std::max(1.0f, 0.0012f * wm.H)};
    d.rot = std::atan2(dy, dx);
    d.color = o.tint({0.75f, 0.8f, 0.85f, 0.55f * a});
    o.push(std::move(d));
  }
}

// Without the GPU light (no d3graphics2d): a drawn beam and spectrum fan.
void draw_prism_standin(Out& o, const PrismGeom& g, const WorldMap& wm, float a) {
  const auto beam = [&](vec2 from, float ang, float len, float width, vec3 col, float alpha) {
    const vec2 dir{std::cos(ang), std::sin(ang)};
    const vec2 mid = wm.to_px({from.x + dir.x * len * 0.5f, from.y + dir.y * len * 0.5f});
    SpriteDraw d;
    d.pos = mid;
    d.size = {len / wm.k, width / wm.k};
    d.rot = -ang;
    d.image = "builtin:beam";
    d.blend = Blend2D::Add;
    d.color = o.tint(rgba(col, alpha * a));
    o.push(std::move(d));
  };
  beam({g.target.x - std::cos(g.a_in) * g.dist, g.target.y - std::sin(g.a_in) * g.dist}, g.a_in, g.dist,
       g.width * 0.6f, {1, 1, 1}, 0.35f);
  const vec3 spec[] = {{1, 0.15f, 0.1f}, {1, 0.55f, 0.1f}, {1, 0.95f, 0.2f}, {0.2f, 1, 0.3f},
                       {0.1f, 0.6f, 1}, {0.25f, 0.2f, 1}, {0.6f, 0.2f, 1}};
  const float base = g.a_in - 0.66f;  // ~ minimum deviation of the clip's flint prism
  for (int i = 0; i < 7; ++i)
    beam(g.pc, base - float(i) * 0.028f, 20.0f, g.width * 0.9f, spec[i], 0.22f);

}

Fonts fonts(const Settings& s, const std::filesystem::path& root) {
  Fonts f;
  f.ui = &text::default_font();
  f.ui_key = text::font_texture_key("");
  f.word = f.ui;
  f.word_key = f.ui_key;
  if (!s.font.empty() && s.font != "default" && !root.empty()) {
    std::string err;
    if (const text::FontAtlas* a = text::font_by_name(s.font, root, err)) {
      f.word = a;
      f.word_key = text::font_texture_key(s.font);
    } else {
      static std::string logged;
      if (logged != err) Log::warn("splash: font '{}': {}; using the default font", s.font, err);
      logged = err;
    }
  }
  return f;
}

}  // namespace

FrameInfo build_frame(const Settings& s, double t, int width, int height, Frame2D& frame, ILight2DBackend* light,
                      Renderer2D* renderer, bool offline, const std::filesystem::path& project_root, float master) {
  FrameInfo info;
  if (width <= 0 || height <= 0) return info;
  Ctx c{s, resolve_colors(s), metrics(s, width, height), {}, fonts(s, project_root)};
  c.L = layout(s, c.m);
  c.word_bold = 0.16f * std::clamp(s.weight, 0.0f, 1.0f);
  c.outro = outro_start(s);
  c.dur = duration(s);
  c.hit = hit_time(s);
  const bool prism = s.style == "prism";
  if (prism) {  // the clip is always on black; palette text colours that would vanish fall back to grey
    c.col.bg = {0, 0, 0};
    if (c.col.light_bg) c.col.sub = {0.44f, 0.47f, 0.52f};
    c.col.line = mix3(c.col.bg, c.col.sub, 0.45f);
    c.col.light_bg = false;
  }
  frame.clear = {c.col.bg.x, c.col.bg.y, c.col.bg.z, 1.0f};

  Out o;
  o.ui = &frame.ui;
  o.master = std::clamp(master, 0.0f, 1.0f);
  const bool trail = s.style == "oled" || s.trail;

  std::vector<Particle> parts;
  if (s.style == "assemble" && t < kPartFadeAt + kPartFade + 0.5) parts = make_particles(c);

  const Lock live = eval_lock(c, t);
  if (trail) {  // ghosts: the same timeline a little late, accent-coloured, behind the text
    constexpr int kGhosts = 6;
    const double lag = std::clamp(double(s.trail_length_ms), 15.0, 80.0) / 1000.0;
    const float str = std::clamp(s.trail_strength, 0.2f, 1.0f);
    for (int k = kGhosts; k >= 1; --k) {
      Out g = o;
      g.count = 0;
      g.ghost = true;
      g.ghost_color = c.col.acc;
      g.ghost_alpha = str * (1.0f - float(k - 1) / float(kGhosts));
      const double tk = t - double(k) * lag;
      if (!parts.empty()) draw_particles(g, c, parts, tk);
      const Lock lk = eval_lock(c, tk);
      draw_lockup(g, c, lk, c.col.fg, &live);
      o.count += g.count;
    }
  }

  if (!parts.empty()) draw_particles(o, c, parts, t);
  const Lock& k = live;
  if (prism) {
    // Two-tone steel (the prototype's metal gradient): dark body, lighter upper half.
    draw_lockup(o, c, k, {0.30f, 0.32f, 0.35f});
    Lock top = k;
    const float split = 0.5f;
    top.made.alpha = top.sub.alpha = top.line.alpha = 0;
    top.word.clip_bottom = split;
    draw_lockup(o, c, top, {0.52f, 0.55f, 0.59f});
    const WorldMap wm{c.m.W, c.m.H, 9.0f / c.m.H};
    const PrismGeom g = prism_geom(c, k, wm, t);
    const float la = prism_light(c, t);
    bool drawn = false;
    if (light && renderer && std::string_view(light->name()) == "d3graphics2d" && la > 0.0f) {
      Light2DScene ls;
      LightSource2 b;
      b.kind = LightSource2::Beam;
      b.dir = {std::cos(g.a_in), std::sin(g.a_in)};
      b.pos = {g.target.x - b.dir.x * g.dist, g.target.y - b.dir.y * g.dist};
      b.width = g.width;
      b.power = 0.45f;
      b.softness = 1.0f;
      b.spectral = true;
      b.temperature_k = 6504.0f;
      ls.lights.push_back(b);
      LightShape2 glass;
      glass.kind = LightSurface2::Glass;
      glass.pts = prism_pts(g);
      glass.ior = 1.62f;
      glass.abbe = 6.0f;
      glass.bevel = 0.035f;
      glass.height = 0.035f;
      glass.tint = {0.995f, 0.995f, 0.995f};
      ls.shapes.push_back(glass);
      light->set_scene(ls);
      std::vector<SpriteDraw> lq;
      LightFrame lf;
      lf.view.center = {0, 0};
      lf.view.view_height = 9.0f;
      lf.width = width;
      lf.height = height;
      lf.overlay = &lq;
      lf.renderer = renderer;
      lf.offline = offline;
      light->render(lf);
      info.light_error = light->last_error();
      for (SpriteDraw& q : lq) {  // the full-view light quad, moved into screen space
        q.pos = {0.5f * c.m.W, 0.5f * c.m.H};
        q.size = {c.m.W, c.m.H};
        q.color = {la * o.master, la * o.master, la * o.master, 1.0f};
        frame.ui.push_back(std::move(q));
        ++o.count;
        drawn = true;
      }
    }
    if (!drawn && la > 0.0f) draw_prism_standin(o, g, wm, la);
    info.light = drawn;
    draw_prism_body(o, g, wm, la);
  } else {
    draw_lockup(o, c, k, c.col.fg);
  }
  if (s.style == "oled") draw_curtain(o, c, t);
  if (s.demo_game) info.demo_line = draw_demo(o, c, t);
  info.quads = o.count;
  return info;
}

bool shoot(SceneShooter& shooter, const Settings& s, double t, const std::filesystem::path& project_root,
           const ShotOptions& opt, ShotResult& out, std::string& error, FrameInfo* info) {
  if (!std::isfinite(t) || t < 0.0 || t > 60.0) {
    error = "splash time must be 0..60 s";
    return false;
  }
  FrameInfo fi;
  const bool ok = shooter.shoot_frame(
      project_root, opt,
      [&](Frame2D& frame, ILight2DBackend& light, Renderer2D& renderer) {
        fi = build_frame(s, t, opt.width, opt.height, frame, &light, &renderer, true, project_root);
      },
      out, error);
  if (fi.light_error.empty()) out.light_error.clear();  // a stale error of an earlier scene
  if (info) *info = fi;
  return ok;
}

bool render_shot(const Settings& s, double t, const std::filesystem::path& project_root, const ShotOptions& opt,
                 ShotResult& out, std::string& error, FrameInfo* info) {
  const std::uint32_t before = Renderer2D::validation_errors();
  SceneShooter shooter;
  if (!shoot(shooter, s, t, project_root, opt, out, error, info)) return false;
  out.validation_errors = Renderer2D::validation_errors() - before;
  return true;
}

void append_game_fade_in(const Settings& s, double since_end, int width, int height, Frame2D& frame) {
  if (since_end >= kGameFadeIn || width <= 0 || height <= 0) return;
  Colors col = resolve_colors(s);
  if (s.style == "prism") col.bg = {0, 0, 0};
  const float a = 1.0f - float(bez(kInOut, std::max(0.0, since_end) / kGameFadeIn));
  SpriteDraw d;
  d.pos = {0.5f * float(width), 0.5f * float(height)};
  d.size = {float(width), float(height)};
  d.color = {col.bg.x, col.bg.y, col.bg.z, a};
  frame.ui.push_back(std::move(d));
}

bool is_skip_input(const InputEvent& e) {
  switch (e.type) {
    case InputEvent::Type::Key:
    case InputEvent::Type::MouseButton:
    case InputEvent::Type::PadButton: return e.down;
    case InputEvent::Type::Touch: return e.phase == InputEvent::Phase::Began;
    default: return false;
  }
}

Player::Player(Settings s, std::filesystem::path project_root) : s_(std::move(s)), root_(std::move(project_root)) {}

void Player::advance(double dt) {
  if (!(dt > 0.0)) return;
  t_ += std::min(dt, kMaxStep);
}

void Player::skip() {
  if (skip_at_ < 0.0 && t_ >= kSkipAfter && t_ < outro_start(s_)) skip_at_ = t_;
}

bool Player::on_input(const InputEvent& e) {
  if (!is_skip_input(e) || skipping()) return false;
  skip();
  return skipping();
}

bool Player::done() const {
  if (skipping()) return t_ >= skip_at_ + kSkipFade;
  return t_ >= duration(s_);
}

float Player::master() const {
  if (!skipping()) return 1.0f;
  return 1.0f - float(bez(kInOut, std::clamp((t_ - skip_at_) / kSkipFade, 0.0, 1.0)));
}

FrameInfo Player::build(Frame2D& frame, ILight2DBackend* light, Renderer2D* renderer, int width, int height,
                        bool offline) const {
  return build_frame(s_, std::min(t_, duration(s_)), width, height, frame, light, renderer, offline, root_, master());
}

}  // namespace d3::splash
