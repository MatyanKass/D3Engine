// Fonts, SDF atlas and layout. See font.h.
#include "text/font.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "core/log.h"
#include "core/paths.h"

namespace d3::text {

// The embedded default font (generated from assets/fonts/Inter-Regular.ttf).
extern const unsigned char kInterRegular[];
extern const std::size_t kInterRegular_size;

struct FontAtlas::Impl {
  std::vector<std::uint8_t> ttf;
  stbtt_fontinfo info{};
  float scale = 1.0f;
};

FontAtlas::FontAtlas() : impl_(std::make_unique<Impl>()) {}
FontAtlas::~FontAtlas() = default;

const std::vector<int>& FontAtlas::default_charset() {
  static const std::vector<int> cs = [] {
    std::vector<int> v;
    for (int c = 0x20; c <= 0x7E; ++c) v.push_back(c);    // ASCII
    for (int c = 0xA0; c <= 0xFF; ++c) v.push_back(c);    // Latin-1
    for (int c = 0x400; c <= 0x45F; ++c) v.push_back(c);  // Cyrillic (Russian, Ukrainian, Belarusian, ...)
    for (int c : {0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E, 0x2022, 0x2026, 0x2116, 0x20AC,
                  0x2190, 0x2191, 0x2192, 0x2193})
      v.push_back(c);
    std::sort(v.begin(), v.end());
    return v;
  }();
  return cs;
}

bool FontAtlas::build(const std::uint8_t* ttf, std::size_t size, std::string& error, const std::vector<int>* charset) {
  Impl& m = *impl_;
  if (!ttf || size < 12 || size > (64u << 20)) {
    error = "not a font file";
    return false;
  }
  m.ttf.assign(ttf, ttf + size);
  const int offset = stbtt_GetFontOffsetForIndex(m.ttf.data(), 0);
  if (offset < 0 || !stbtt_InitFont(&m.info, m.ttf.data(), offset)) {
    error = "unsupported or broken TrueType/OpenType font";
    return false;
  }
  m.scale = stbtt_ScaleForMappingEmToPixels(&m.info, kBasePx);
  int asc = 0, desc = 0, gap = 0;
  stbtt_GetFontVMetrics(&m.info, &asc, &desc, &gap);
  ascent_ = float(asc) * m.scale;
  descent_ = float(desc) * m.scale;
  line_gap_ = float(gap) * m.scale;

  struct Baked {
    Glyph g;
    int w = 0, h = 0;
    std::vector<std::uint8_t> px;
  };
  std::vector<Baked> baked;
  const std::vector<int>& cs = charset ? *charset : default_charset();
  const float onedge = 128.0f, dist_scale = onedge / float(kPaddingPx);
  for (int cp : cs) {
    const int gi = stbtt_FindGlyphIndex(&m.info, cp);
    if (gi == 0 && cp != 0x20) continue;  // the font has no such character
    Baked b;
    b.g.codepoint = cp;
    b.g.index = gi;
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&m.info, gi, &adv, &lsb);
    b.g.advance = float(adv) * m.scale;
    int xoff = 0, yoff = 0;
    unsigned char* sdf = stbtt_GetGlyphSDF(&m.info, m.scale, gi, kPaddingPx, static_cast<unsigned char>(onedge),
                                           dist_scale, &b.w, &b.h, &xoff, &yoff);
    if (sdf && b.w > 0 && b.h > 0) {
      b.px.assign(sdf, sdf + std::size_t(b.w) * std::size_t(b.h));
      b.g.x0 = float(xoff);
      b.g.y0 = float(yoff);
      b.g.x1 = float(xoff + b.w);
      b.g.y1 = float(yoff + b.h);
    } else {
      b.w = b.h = 0;
    }
    if (sdf) stbtt_FreeSDF(sdf, nullptr);
    baked.push_back(std::move(b));
  }
  if (baked.empty()) {
    error = "the font has none of the characters of the atlas";
    return false;
  }

  // Shelf packing, tallest first (deterministic: ties by code point). Slot 0: the white block.
  std::vector<std::size_t> order(baked.size());
  for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return baked[a].h > baked[b].h; });
  const int W = kAtlasWidth, pad = 1, white = 6;
  int x = white + pad, y = 0, shelf = white;
  std::vector<std::pair<int, int>> pos(baked.size(), {0, 0});
  for (std::size_t i : order) {
    const Baked& b = baked[i];
    if (b.w == 0) continue;
    if (x + b.w > W) {
      x = 0;
      y += shelf + pad;
      shelf = 0;
    }
    pos[i] = {x, y};
    x += b.w + pad;
    shelf = std::max(shelf, b.h);
  }
  int H = 64;
  while (H < y + shelf) H *= 2;
  width_ = W;
  height_ = H;
  alpha_.assign(std::size_t(W) * std::size_t(H), 0);
  for (int yy = 0; yy < white; ++yy)
    for (int xx = 0; xx < white; ++xx) alpha_[std::size_t(yy) * W + std::size_t(xx)] = 255;
  white_uv_ = {3.0f / float(W), 3.0f / float(H), 3.0f / float(W), 3.0f / float(H)};  // centre of the block
  glyphs_.clear();
  for (std::size_t i = 0; i < baked.size(); ++i) {
    Baked& b = baked[i];
    if (b.w > 0) {
      const auto [px, py] = pos[i];
      for (int r = 0; r < b.h; ++r)
        std::memcpy(&alpha_[std::size_t(py + r) * W + std::size_t(px)], &b.px[std::size_t(r) * std::size_t(b.w)],
                    std::size_t(b.w));
      b.g.u0 = float(px) / float(W);
      b.g.v0 = float(py) / float(H);
      b.g.u1 = float(px + b.w) / float(W);
      b.g.v1 = float(py + b.h) / float(H);
    }
    glyphs_.push_back(b.g);
  }
  std::sort(glyphs_.begin(), glyphs_.end(), [](const Glyph& a, const Glyph& b) { return a.codepoint < b.codepoint; });
  fallback_ = 0;
  for (std::size_t i = 0; i < glyphs_.size(); ++i)
    if (glyphs_[i].codepoint == '?') fallback_ = i;
  return true;
}

const Glyph* FontAtlas::glyph(int cp) const {
  auto it = std::lower_bound(glyphs_.begin(), glyphs_.end(), cp, [](const Glyph& g, int c) { return g.codepoint < c; });
  return it != glyphs_.end() && it->codepoint == cp ? &*it : nullptr;
}

const Glyph& FontAtlas::glyph_or_fallback(int cp) const {
  const Glyph* g = glyph(cp);
  return g ? *g : glyphs_[fallback_];
}

float FontAtlas::kern(const Glyph& a, const Glyph& b) const {
  return float(stbtt_GetGlyphKernAdvance(&impl_->info, a.index, b.index)) * impl_->scale;
}

std::vector<std::uint8_t> FontAtlas::rgba() const {
  std::vector<std::uint8_t> out(alpha_.size() * 4, 255);
  for (std::size_t i = 0; i < alpha_.size(); ++i) out[i * 4 + 3] = alpha_[i];
  return out;
}

// ---- fonts by name -------------------------------------------------------------

const FontAtlas& default_font() {
  static const FontAtlas* font = [] {
    auto* f = new FontAtlas();  // lives for the process
    std::string err;
    if (!f->build(kInterRegular, kInterRegular_size, err)) Log::error("text: default font: {}", err);
    return f;
  }();
  return *font;
}

const FontAtlas* font_by_name(const std::string& name, const std::filesystem::path& root, std::string& error) {
  if (name.empty() || name == "default") return &default_font();
  static std::mutex mu;
  static std::map<std::string, std::unique_ptr<FontAtlas>> cache;  // key: root|name
  std::lock_guard<std::mutex> lock(mu);
  const std::u8string r8 = root.generic_u8string();
  const std::string key = std::string(r8.begin(), r8.end()) + "|" + name;
  if (auto it = cache.find(key); it != cache.end()) return it->second.get();
  const std::filesystem::path ext = std::filesystem::path(name).extension();
  if (ext != ".ttf" && ext != ".otf" && ext != ".TTF" && ext != ".OTF") {
    error = "font '" + name + "': use a project .ttf/.otf file or \"default\"";
    return nullptr;
  }
  std::filesystem::path full;
  if (root.empty() || !resolve_inside(root, name, full, error)) {
    if (error.empty()) error = "no project folder for font '" + name + "'";
    return nullptr;
  }
  std::error_code ec;
  const auto size = std::filesystem::file_size(full, ec);
  if (ec || size > (32u << 20)) {
    error = "font '" + name + "': cannot read (missing or over 32 MB)";
    return nullptr;
  }
  std::ifstream f(full, std::ios::binary);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto atlas = std::make_unique<FontAtlas>();
  if (!atlas->build(bytes.data(), bytes.size(), error)) {
    error = "font '" + name + "': " + error;
    return nullptr;
  }
  if (cache.size() >= 8) cache.erase(cache.begin());
  return cache.emplace(key, std::move(atlas)).first->second.get();
}

std::string font_texture_key(const std::string& name) {
  return name.empty() || name == "default" ? std::string("builtin:font") : "font:" + name;
}

bool is_font_texture_key(std::string_view key, std::string& font_name) {
  if (key == "builtin:font") {
    font_name = "default";
    return true;
  }
  if (key.starts_with("font:")) {
    font_name = std::string(key.substr(5));
    return true;
  }
  return false;
}

bool parse_align(std::string_view s, Align& out) {
  if (s == "left") out = Align::Left;
  else if (s == "center") out = Align::Center;
  else if (s == "right") out = Align::Right;
  else return false;
  return true;
}

// ---- layout ---------------------------------------------------------------------

std::vector<int> utf8_decode(std::string_view s, std::size_t max_chars) {
  std::vector<int> out;
  std::size_t i = 0;
  while (i < s.size() && out.size() < max_chars) {
    const auto c = static_cast<unsigned char>(s[i]);
    int cp = 0xFFFD, n = 1;
    if (c < 0x80) cp = c;
    else if ((c >> 5) == 0x6) cp = c & 0x1F, n = 2;
    else if ((c >> 4) == 0xE) cp = c & 0x0F, n = 3;
    else if ((c >> 3) == 0x1E) cp = c & 0x07, n = 4;
    else {
      out.push_back(0xFFFD);
      ++i;
      continue;
    }
    if (i + std::size_t(n) > s.size()) {
      out.push_back(0xFFFD);
      break;
    }
    bool ok = true;
    for (int k = 1; k < n; ++k) {
      const auto cc = static_cast<unsigned char>(s[i + std::size_t(k)]);
      if ((cc >> 6) != 0x2) ok = false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    out.push_back(ok ? cp : 0xFFFD);
    i += ok ? std::size_t(n) : 1;
  }
  return out;
}

namespace {

struct Line {
  std::size_t begin = 0, end = 0;  // code point range, end exclusive (trailing break/space excluded)
  float width = 0;                 // atlas px
};

// Width of cps[b, e) in atlas px with kerning.
float run_width(const FontAtlas& f, const std::vector<int>& cps, std::size_t b, std::size_t e) {
  float w = 0;
  const Glyph* prev = nullptr;
  for (std::size_t i = b; i < e; ++i) {
    const Glyph& g = f.glyph_or_fallback(cps[i]);
    if (prev) w += f.kern(*prev, g);
    w += g.advance;
    prev = &g;
  }
  return w;
}

std::vector<Line> break_lines(const FontAtlas& f, const std::vector<int>& cps, float wrap_px) {
  std::vector<Line> lines;
  std::size_t start = 0;
  while (start <= cps.size()) {
    std::size_t i = start;
    std::size_t last_space = std::string::npos;
    float pen = 0;
    const Glyph* prev = nullptr;
    std::size_t brk = cps.size(), next = cps.size() + 1;
    for (; i < cps.size(); ++i) {
      if (cps[i] == '\n') {
        brk = i;
        next = i + 1;
        break;
      }
      const Glyph& g = f.glyph_or_fallback(cps[i]);
      const float adv = (prev ? f.kern(*prev, g) : 0.0f) + g.advance;
      if (wrap_px > 0 && pen + adv > wrap_px && i > start && cps[i] != ' ') {
        if (last_space != std::string::npos) {
          brk = last_space;
          next = last_space + 1;
        } else {
          brk = i;  // a word longer than the line: break inside it
          next = i;
        }
        break;
      }
      if (cps[i] == ' ') last_space = i;
      pen += adv;
      prev = &g;
    }
    Line ln{start, brk, 0};
    while (ln.end > ln.begin && cps[ln.end - 1] == ' ') --ln.end;  // trailing spaces do not count
    ln.width = run_width(f, cps, ln.begin, ln.end);
    lines.push_back(ln);
    if (next > cps.size()) break;
    start = next;
  }
  return lines;
}

}  // namespace

void layout_text(const FontAtlas& f, std::string_view utf8, float size, Align align, float wrap_width,
                 TextLayout& out) {
  out.quads.clear();
  out.width = out.height = 0;
  out.lines = 0;
  if (f.glyph_count() == 0 || !(size > 0.0f) || !std::isfinite(size)) return;
  const float k = size / FontAtlas::kBasePx;
  const float wrap_px = wrap_width > 0.0f && std::isfinite(wrap_width) ? wrap_width / k : 0.0f;
  const std::vector<int> cps = utf8_decode(utf8);
  const std::vector<Line> lines = break_lines(f, cps, wrap_px);
  float box_px = wrap_px;
  if (box_px <= 0)
    for (const Line& l : lines) box_px = std::max(box_px, l.width);
  const float lh = f.line_height();
  out.quads.reserve(cps.size());
  for (std::size_t li = 0; li < lines.size(); ++li) {
    const Line& l = lines[li];
    float pen = align == Align::Left ? 0.0f : align == Align::Center ? (box_px - l.width) * 0.5f : box_px - l.width;
    const float base = f.ascent() + float(li) * lh;
    const Glyph* prev = nullptr;
    for (std::size_t i = l.begin; i < l.end; ++i) {
      const Glyph& g = f.glyph_or_fallback(cps[i]);
      if (prev) pen += f.kern(*prev, g);
      if (g.visible())
        out.quads.push_back(TextQuad{(pen + g.x0) * k, (base + g.y0) * k, (pen + g.x1) * k, (base + g.y1) * k, g.u0,
                                     g.v0, g.u1, g.v1});
      pen += g.advance;
      prev = &g;
    }
  }
  out.lines = int(lines.size());
  out.width = box_px * k;
  out.height = float(lines.size()) * lh * k;
}

vec2 measure_text(const FontAtlas& f, std::string_view utf8, float size, float wrap_width) {
  TextLayout l;
  layout_text(f, utf8, size, Align::Left, wrap_width, l);
  return {l.width, l.height};
}

}  // namespace d3::text
