// Text and UI quads. See ui_draw.h.
#include "ui/ui_draw.h"

#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "scene/scene.h"
#include "text/font.h"
#include "ui/ui.h"

namespace d3 {

namespace {

text::Align to_align(TextAlign a) {
  return a == TextAlign::Left ? text::Align::Left : a == TextAlign::Right ? text::Align::Right : text::Align::Center;
}

const text::FontAtlas* font_for(const std::string& name, const std::filesystem::path& root) {
  std::string err;
  const text::FontAtlas* f = text::font_by_name(name, root, err);
  if (!f) {
    static std::string last;  // say it once per font, not every frame
    if (err != last) Log::warn("text: {}; using the default font", err);
    last = err;
    f = &text::default_font();
  }
  return f;
}

// One panel quad sampling the atlas' white block (no SDF): batches with the glyphs.
void push_rect(std::vector<SpriteDraw>& out, const std::string& tex, vec4 white, float x, float y, float w, float h,
               vec4 color) {
  if (w <= 0 || h <= 0 || color.w <= 0) return;
  SpriteDraw s;
  s.pos = {x + w * 0.5f, y + h * 0.5f};
  s.size = {w, h};
  s.color = color;
  s.image = tex;
  s.uv = white;
  out.push_back(std::move(s));
}

// Glyph quads of a laid-out text whose box top-left is at (x, y), screen pixels.
void push_text_screen(std::vector<SpriteDraw>& out, const std::string& tex, const text::TextLayout& l, float x,
                      float y, vec4 color) {
  for (const text::TextQuad& q : l.quads) {
    SpriteDraw s;
    s.pos = {x + (q.x0 + q.x1) * 0.5f, y + (q.y0 + q.y1) * 0.5f};
    s.size = {q.x1 - q.x0, q.y1 - q.y0};
    s.color = color;
    s.image = tex;
    s.uv = {q.u0, q.v0, q.u1, q.v1};
    s.sdf = true;
    out.push_back(std::move(s));
  }
}

void ui_text(std::vector<SpriteDraw>& out, const std::filesystem::path& root, const std::string& str,
             const std::string& font, float size, vec4 color, TextAlign align, TextVAlign valign, bool wrap,
             const UiNode& n) {
  if (str.empty()) return;
  const text::FontAtlas* f = font_for(font, root);
  text::TextLayout l;
  text::layout_text(*f, str, size, to_align(align), wrap ? n.w : 0.0f, l);
  float x = n.x;
  if (!wrap) x = align == TextAlign::Left ? n.x : align == TextAlign::Right ? n.x + n.w - l.width : n.x + (n.w - l.width) * 0.5f;
  const float y = valign == TextVAlign::Top ? n.y : valign == TextVAlign::Bottom ? n.y + n.h - l.height : n.y + (n.h - l.height) * 0.5f;
  // Whole pixels: crisper small UI text.
  push_text_screen(out, text::font_texture_key(font), l, std::round(x), std::round(y), color);
}

}  // namespace

void append_ui_label(Frame2D& frame, const std::string& str, float x, float y, float size, vec4 color) {
  const text::FontAtlas& f = text::default_font();
  text::TextLayout l;
  text::layout_text(f, str, size, text::Align::Left, 0.0f, l);
  const std::string tex = text::font_texture_key("");
  const float pad = size * 0.2f;
  push_rect(frame.ui, tex, f.white_uv(), x - pad, y - pad * 0.5f, l.width + 2 * pad, l.height + pad,
            {0.0f, 0.0f, 0.0f, 0.6f});
  push_text_screen(frame.ui, tex, l, std::round(x), std::round(y), color);
}

float sim_slowed_text_px(int height) { return std::max(11.0f, 19.0f * float(height) / 1080.0f); }

void append_sim_slowed_overlay(Frame2D& frame, int width, int height) {
  if (width <= 0 || height <= 0) return;
  const text::FontAtlas& f = text::default_font();
  const float size = sim_slowed_text_px(height);
  const float margin = std::round(size * 0.8f);  // screen edge -> backing
  const float pad_x = std::round(size * 0.6f), pad_y = std::round(size * 0.35f);
  const float max_w = float(width) - 2.0f * (margin + pad_x);
  const vec2 one_line = text::measure_text(f, kSimSlowedText, size, 0.0f);
  text::TextLayout l;
  text::layout_text(f, kSimSlowedText, size, text::Align::Right, one_line.x > max_w ? std::max(1.0f, max_w) : 0.0f, l);
  const std::string tex = text::font_texture_key("");
  const float x = std::round(float(width) - margin - pad_x - l.width);
  const float y = std::round(margin + pad_y);
  push_rect(frame.ui, tex, f.white_uv(), x - pad_x, y - pad_y, l.width + 2 * pad_x, l.height + 2 * pad_y,
            {0.04f, 0.04f, 0.06f, 0.62f});
  push_text_screen(frame.ui, tex, l, x, y, {1.0f, 0.93f, 0.78f, 1.0f});
}

void append_text_and_ui(const Scene& scene, const std::filesystem::path& root, Frame2D& frame, int width, int height) {
  // World text: glyph quads in meters around the entity, rotated/scaled with it.
  text::TextLayout l;
  for (const auto& [id, e] : scene.entities()) {
    if (!e.text || e.text->text.empty()) continue;
    const Text& t = *e.text;
    const Transform2D w = scene.world_transform(id);
    const text::FontAtlas* f = font_for(t.font, root);
    text::layout_text(*f, t.text, t.size, to_align(t.align), t.wrap_width, l);
    // Box origin relative to the entity: horizontal by align, vertical by valign (layout is Y down).
    const float ox = t.align == TextAlign::Left ? 0.0f : t.align == TextAlign::Right ? -l.width : -l.width * 0.5f;
    const float oy = t.valign == TextVAlign::Top ? 0.0f : t.valign == TextVAlign::Bottom ? l.height : l.height * 0.5f;
    const float c = std::cos(w.rot), s = std::sin(w.rot);
    const std::string tex = text::font_texture_key(t.font);
    for (const text::TextQuad& q : l.quads) {
      // Local (Y up): x = ox + layout x, y = oy - layout y.
      const float lx = (ox + (q.x0 + q.x1) * 0.5f) * w.scale.x;
      const float ly = (oy - (q.y0 + q.y1) * 0.5f) * w.scale.y;
      SpriteDraw sd;
      sd.pos = {w.pos.x + c * lx - s * ly, w.pos.y + s * lx + c * ly};
      sd.rot = w.rot;
      sd.size = {(q.x1 - q.x0) * w.scale.x, (q.y1 - q.y0) * w.scale.y};
      sd.color = t.color;
      sd.layer = w.layer;
      sd.image = tex;
      sd.uv = {q.u0, q.v0, q.u1, q.v1};
      sd.sdf = true;
      frame.sprites.push_back(std::move(sd));
    }
  }

  // Screen-space UI.
  std::vector<UiNode> nodes;
  layout_ui(scene, float(width), float(height), nodes);
  const text::FontAtlas& def = text::default_font();
  const std::string def_tex = text::font_texture_key("");
  for (const UiNode& n : nodes) {
    const Entity& e = *scene.find(n.id);
    if (e.ui_panel) push_rect(frame.ui, def_tex, def.white_uv(), n.x, n.y, n.w, n.h, e.ui_panel->color);
    if (e.ui_button) {
      const UiButton& b = *e.ui_button;
      const vec4 bg = b.disabled ? b.disabled_color : b.pressed ? b.pressed_color : b.hovered ? b.hover_color : b.color;
      push_rect(frame.ui, def_tex, def.white_uv(), n.x, n.y, n.w, n.h, bg);
      vec4 tc = b.text_color;
      if (b.disabled) tc.w *= 0.5f;
      ui_text(frame.ui, root, b.text, b.font, b.size, tc, TextAlign::Center, TextVAlign::Middle, false, n);
    }
    if (e.ui_text) {
      const UiText& t = *e.ui_text;
      ui_text(frame.ui, root, t.text, t.font, t.size, t.color, t.align, t.valign, t.wrap, n);
    }
  }
}

}  // namespace d3
