// Text: SDF atlas (Latin + Cyrillic), UTF-8, layout math (advance, wrap, align).
#include <doctest/doctest.h>

#include <initializer_list>
#include <chrono>
#include <string>

#include "text/font.h"

using namespace d3::text;

TEST_CASE("text_atlas_has_latin_and_cyrillic") {
  const FontAtlas& f = default_font();
  REQUIRE(f.glyph_count() > 250);
  for (int cp : std::initializer_list<int>{'A', 'z', '0', '?', 0x410 /*А*/, 0x44F /*я*/, 0x401 /*Ё*/, 0x451 /*ё*/, 0x404 /*Є*/, 0x2014, 0x2116})
    CHECK_MESSAGE(f.has(cp), cp);
  CHECK(f.width() == FontAtlas::kAtlasWidth);
  CHECK(f.height() <= 1024);  // fits a phone-friendly texture
  MESSAGE("default atlas " << f.width() << "x" << f.height() << ", " << f.glyph_count() << " glyphs");
  // The Cyrillic glyph has an SDF: inside (> 0.5) at its centre-ish, outside at the border.
  const Glyph& zhe = f.glyph_or_fallback(0x416);  // Ж
  REQUIRE(zhe.visible());
  const int x0 = int(zhe.u0 * f.width()), y0 = int(zhe.v0 * f.height());
  const int x1 = int(zhe.u1 * f.width()), y1 = int(zhe.v1 * f.height());
  int inside = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) inside += f.alpha()[std::size_t(y) * std::size_t(f.width()) + std::size_t(x)] > 128;
  CHECK(inside > 20);
  CHECK(f.alpha()[std::size_t(y0) * std::size_t(f.width()) + std::size_t(x0)] < 64);  // padding corner: outside
  // Unknown characters fall back to '?'.
  CHECK(f.glyph_or_fallback(0x4E00).codepoint == '?');
  // The white block for panels.
  const auto w = f.white_uv();
  CHECK(f.alpha()[std::size_t(w.y * f.height()) * std::size_t(f.width()) + std::size_t(w.x * f.width())] == 255);
}

TEST_CASE("text_utf8_decode") {
  const auto cps = utf8_decode("Aя€\xff");
  REQUIRE(cps.size() == 4);
  CHECK(cps[0] == 'A');
  CHECK(cps[1] == 0x44F);
  CHECK(cps[2] == 0x20AC);
  CHECK(cps[3] == 0xFFFD);
  CHECK(utf8_decode(std::string(10000, 'a')).size() == kMaxChars);
}

TEST_CASE("text_layout_math") {
  const FontAtlas& f = default_font();
  TextLayout l;
  // Width scales linearly with size; height = lines * line height.
  layout_text(f, "Hello", 32.0f, Align::Left, 0, l);
  REQUIRE(l.lines == 1);
  CHECK(l.quads.size() == 5);
  const float w32 = l.width;
  CHECK(l.height == doctest::Approx(f.line_height()));
  layout_text(f, "Hello", 16.0f, Align::Left, 0, l);
  CHECK(l.width == doctest::Approx(w32 * 0.5f));
  // Advance: "ii" is two advances of 'i' (no kerning pair for i-i).
  layout_text(f, "ii", 32.0f, Align::Left, 0, l);
  CHECK(l.width == doctest::Approx(2 * f.glyph('i')->advance + f.kern(*f.glyph('i'), *f.glyph('i'))));
  // Spaces have no quad; a newline breaks.
  layout_text(f, "a b\nc", 32.0f, Align::Left, 0, l);
  CHECK(l.quads.size() == 3);
  CHECK(l.lines == 2);
  CHECK(l.quads[2].y0 > l.quads[0].y0 + f.line_height() * 0.5f);
  // Word wrap: a narrow box breaks at spaces, never wider than the box.
  layout_text(f, "one two three four five", 32.0f, Align::Left, 120.0f, l);
  CHECK(l.lines >= 3);
  CHECK(l.width == doctest::Approx(120.0f));
  for (const TextQuad& q : l.quads) CHECK(q.x1 <= 120.0f + 2.0f);
  // A word longer than the line is broken inside.
  layout_text(f, "Привет-мир-как-дела", 20.0f, Align::Left, 40.0f, l);
  CHECK(l.lines > 2);
  // Alignment: centre puts a short line in the middle of the wrap box, right at its end.
  TextLayout c, r;
  layout_text(f, "I", 32.0f, Align::Center, 200.0f, c);
  layout_text(f, "I", 32.0f, Align::Right, 200.0f, r);
  REQUIRE(c.quads.size() == 1);
  const float mid = (c.quads[0].x0 + c.quads[0].x1) * 0.5f;
  CHECK(mid == doctest::Approx(100.0f).epsilon(0.05));
  CHECK(r.quads[0].x1 > 190.0f);
  // measure = layout box.
  const auto m = measure_text(f, "Kinex", 24.0f, 0);
  layout_text(f, "Kinex", 24.0f, Align::Left, 0, l);
  CHECK(m.x == doctest::Approx(l.width));
  CHECK(m.y == doctest::Approx(l.height));
}

TEST_CASE("text_layout_is_deterministic_and_bounded") {
  const FontAtlas& f = default_font();
  TextLayout a, b;
  layout_text(f, "Детерминизм: same text, same quads.", 18.0f, Align::Center, 150.0f, a);
  layout_text(f, "Детерминизм: same text, same quads.", 18.0f, Align::Center, 150.0f, b);
  REQUIRE(a.quads.size() == b.quads.size());
  for (std::size_t i = 0; i < a.quads.size(); ++i) {
    CHECK(a.quads[i].x0 == b.quads[i].x0);
    CHECK(a.quads[i].y1 == b.quads[i].y1);
  }
  layout_text(f, "", 18.0f, Align::Left, 0, a);
  CHECK(a.quads.empty());
  layout_text(f, "x", -1.0f, Align::Left, 0, a);
  CHECK(a.quads.empty());
  layout_text(f, std::string(100000, 'W'), 8.0f, Align::Left, 300.0f, a);
  CHECK(a.quads.size() == kMaxChars);
}

TEST_CASE("text_layout_cpu_cost") {
  const FontAtlas& f = default_font();
  std::string s;
  for (int i = 0; i < 100; ++i) s += "Kinex Ж ";
  TextLayout l;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 100; ++i) layout_text(f, s, 18.0f, Align::Left, 400.0f, l);
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("layout: " << us / (100.0 * double(s.size())) << " us per byte (" << l.quads.size() << " quads)");
  CHECK(l.quads.size() > 500);
}
