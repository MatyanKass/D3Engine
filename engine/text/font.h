// Kinex (D3 Engine) — text: TrueType fonts (stb_truetype) baked into a signed-distance-
// field glyph atlas, and text layout (UTF-8, kerning, line breaks, word wrap, alignment).
//
// One atlas per font holds Latin (ASCII + Latin-1), Cyrillic (U+0400..U+045F) and common
// punctuation (dashes, quotes, ellipsis, numero, euro) as an SDF: the alpha channel is the
// distance to the glyph edge (0.5 = edge, +-kSpreadPx), so one atlas renders crisp text at
// any size and scale (the sprite shader thresholds it). A solid white block in the atlas
// lets UI panels share the atlas texture: panels and text of a UI layer are one draw.
//
// Pure CPU, no GPU: layout is testable and deterministic. The default font is Inter
// Regular (SIL OFL 1.1, assets/fonts), embedded in the engine.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/vec.h"

namespace d3::text {

struct Glyph {
  int codepoint = 0;
  int index = 0;        // font glyph index (kerning)
  float advance = 0;    // pen advance, atlas px
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // quad relative to the pen on the baseline, Y down, atlas px
  float u0 = 0, v0 = 0, u1 = 0, v1 = 0;  // atlas UV (top-left origin)
  bool visible() const { return x1 > x0; }
};

class FontAtlas {
 public:
  static constexpr float kBasePx = 32.0f;   // em size the SDF is baked at
  static constexpr int kPaddingPx = 4;      // SDF spread around each glyph
  static constexpr int kAtlasWidth = 1024;

  FontAtlas();
  ~FontAtlas();
  FontAtlas(const FontAtlas&) = delete;
  FontAtlas& operator=(const FontAtlas&) = delete;

  // Bakes the default charset (or `charset`) from a TTF/OTF in memory. The bytes are copied.
  bool build(const std::uint8_t* ttf, std::size_t size, std::string& error, const std::vector<int>* charset = nullptr);

  // nullptr if the font had no such character; glyph_or_fallback gives '?' then.
  const Glyph* glyph(int codepoint) const;
  const Glyph& glyph_or_fallback(int codepoint) const;
  float kern(const Glyph& a, const Glyph& b) const;  // atlas px
  bool has(int codepoint) const { return glyph(codepoint) != nullptr; }
  std::size_t glyph_count() const { return glyphs_.size(); }

  float ascent() const { return ascent_; }    // atlas px above the baseline (> 0)
  float descent() const { return descent_; }  // atlas px below the baseline (< 0)
  float line_height() const { return ascent_ - descent_ + line_gap_; }

  int width() const { return width_; }
  int height() const { return height_; }
  const std::vector<std::uint8_t>& alpha() const { return alpha_; }  // width*height, top row first
  std::vector<std::uint8_t> rgba() const;                            // white + alpha, for the renderer
  // UV rectangle inside the solid block (panels drawn with the atlas texture, no SDF).
  vec4 white_uv() const { return white_uv_; }

  // The charset every atlas bakes (sorted code points).
  static const std::vector<int>& default_charset();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::vector<Glyph> glyphs_;  // sorted by codepoint
  std::size_t fallback_ = 0;
  float ascent_ = 0, descent_ = 0, line_gap_ = 0;
  int width_ = 0, height_ = 0;
  std::vector<std::uint8_t> alpha_;
  vec4 white_uv_{};
};

// Inter Regular, embedded, baked once per process.
const FontAtlas& default_font();
// "" or "default" -> default_font(); otherwise a project-relative .ttf/.otf inside
// `project_root` (cached, at most 8 fonts). nullptr + error when it cannot be loaded.
const FontAtlas* font_by_name(const std::string& name, const std::filesystem::path& project_root, std::string& error);
// Renderer texture key of a font: "builtin:font" or "font:<name>".
std::string font_texture_key(const std::string& name);
bool is_font_texture_key(std::string_view key, std::string& font_name);

enum class Align { Left, Center, Right };
bool parse_align(std::string_view s, Align& out);

struct TextQuad {
  float x0, y0, x1, y1;  // output units, origin top-left of the text box, Y down
  float u0, v0, u1, v1;
};

struct TextLayout {
  std::vector<TextQuad> quads;  // visible glyphs only
  float width = 0, height = 0;  // box: widest line (or wrap width) x lines * line height
  int lines = 0;
};

// Lays out UTF-8 text at `size` (em size in output units: pixels for UI, meters in the
// world). wrap_width > 0 breaks lines at spaces (or inside a word longer than a line);
// '\n' always breaks. Lines align inside the box. At most kMaxChars characters.
inline constexpr std::size_t kMaxChars = 4096;
void layout_text(const FontAtlas& font, std::string_view utf8, float size, Align align, float wrap_width,
                 TextLayout& out);
// Box size only (same rules, no quads).
vec2 measure_text(const FontAtlas& font, std::string_view utf8, float size, float wrap_width);

// UTF-8 -> code points; invalid bytes become U+FFFD.
std::vector<int> utf8_decode(std::string_view s, std::size_t max_chars = kMaxChars);

}  // namespace d3::text
