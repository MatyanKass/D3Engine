// UI: layout math, button clicks through injected input, ui.* commands, text in a
// `kinex shot` frame, glyph batching and GPU cost at 1080p.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/builtin.h"
#include "core/rng.h"
#include "render2d/image_io.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/shot.h"
#include "runtime/world.h"
#include "text/font.h"
#include "ui/ui.h"
#include "ui/ui_draw.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

const fs::path kDemo = fs::path(KINEX_SOURCE_DIR) / "templates" / "ui-demo";

struct TempCopy {
  fs::path path;
  explicit TempCopy(const fs::path& from) {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_ui_test_" + std::to_string(rng.next_u32()));
    fs::copy(from, path, fs::copy_options::recursive);
  }
  ~TempCopy() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

EntityId add(Scene& s, const char* name, EntityId parent, UiRect r) {
  const EntityId id = s.create(name, parent);
  s.find(id)->ui_rect = r;
  return id;
}

const UiNode* node(const std::vector<UiNode>& v, EntityId id) {
  for (const UiNode& n : v)
    if (n.id == id) return &n;
  return nullptr;
}

Result call(World& w, const std::string& name, json p = json::object()) {
  return w.registry().call(w.context(), name, p, Author::Agent);
}

}  // namespace

TEST_CASE("ui_layout_anchor_pivot_offset_fill") {
  Scene s;
  UiRect centre;
  centre.anchor = {0.5f, 0.5f};
  centre.pivot = {0.5f, 0.5f};
  centre.size = {200, 100};
  const EntityId c = add(s, "Centre", kNoEntity, centre);
  UiRect corner;  // bottom-right, 10 px in
  corner.anchor = {1, 1};
  corner.pivot = {1, 1};
  corner.offset = {-10, -10};
  corner.size = {50, 20};
  const EntityId br = add(s, "Corner", c, corner);
  UiRect fill;  // fills the parent width, 0 height = fill too
  fill.size = {0, 0};
  const EntityId f = add(s, "Fill", c, fill);
  std::vector<UiNode> v;
  layout_ui(s, 1280, 720, v);
  REQUIRE(v.size() == 3);
  CHECK(v[0].id == c);  // parents first
  const UiNode* nc = node(v, c);
  CHECK(nc->x == 540.0f);
  CHECK(nc->y == 310.0f);
  const UiNode* nb = node(v, br);
  CHECK(nb->x == 540.0f + 200 - 10 - 50);
  CHECK(nb->y == 310.0f + 100 - 10 - 20);
  CHECK(nb->depth == 1);
  const UiNode* nf = node(v, f);
  CHECK(nf->w == 200.0f);
  CHECK(nf->h == 100.0f);
  // Hidden: the element and its children vanish.
  s.find(c)->ui_rect->visible = false;
  layout_ui(s, 1280, 720, v);
  CHECK(v.empty());
}

TEST_CASE("ui_layout_stacks_spacing_padding") {
  Scene s;
  UiRect pr;
  pr.offset = {100, 50};
  pr.size = {300, 400};
  const EntityId p = add(s, "Panel", kNoEntity, pr);
  UiLayout lay;
  lay.direction = UiLayout::Vertical;
  lay.spacing = 8;
  lay.padding = {10, 20, 30, 40};
  s.find(p)->ui_layout = lay;
  UiRect a;
  a.size = {0, 40};  // fills the inner width
  UiRect b;
  b.size = {120, 30};
  b.offset = {999, 999};  // ignored inside a stack
  UiRect hidden;
  hidden.visible = false;
  const EntityId ia = add(s, "A", p, a);
  const EntityId ih = add(s, "Hidden", p, hidden);
  const EntityId ib = add(s, "B", p, b);
  std::vector<UiNode> v;
  layout_ui(s, 1280, 720, v);
  const UiNode* na = node(v, ia);
  const UiNode* nb = node(v, ib);
  REQUIRE(na);
  REQUIRE(nb);
  CHECK(node(v, ih) == nullptr);  // takes no space either
  CHECK(na->x == 110.0f);
  CHECK(na->y == 70.0f);
  CHECK(na->w == 300.0f - 10 - 30);
  CHECK(nb->y == 70.0f + 40 + 8);
  CHECK(nb->x == 110.0f);
  CHECK(nb->w == 120.0f);
  // Horizontal.
  s.find(p)->ui_layout->direction = UiLayout::Horizontal;
  layout_ui(s, 1280, 720, v);
  na = node(v, ia);
  nb = node(v, ib);
  CHECK(na->x == 110.0f);
  CHECK(na->w == 260.0f);  // 0 width across a horizontal stack = the inner width
  CHECK(nb->x == 110.0f + 260 + 8);
  CHECK(nb->y == 70.0f);
  // Hit test: topmost first.
  CHECK(ui_hit(s, v, nb->x + 1, nb->y + 1, false) == ib);
  CHECK(ui_hit(s, v, 5, 5, false) == kNoEntity);
}

TEST_CASE("ui_button_click_via_injected_mouse") {
  TempCopy p(kDemo);
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(p.path, err), err);
  const EntityId play = 8, quit = 10, score = 12;
  REQUIRE(w.scene().find(play)->ui_button);
  REQUIRE(call(w, "ui.click", json{{"id", play}}).ok);
  for (int i = 0; i < 3; ++i) w.step();
  CHECK(w.scripts().errors().empty());
  const std::string t = w.scene().find(score)->ui_text->text;
  CHECK(t.find("1 (Play)") != std::string::npos);
  // Hover follows the mouse (it is still over Play).
  CHECK(w.scene().find(play)->ui_button->hovered);
  CHECK_FALSE(w.scene().find(play)->ui_button->pressed);

  // Pressed while held; released outside = no click.
  const Result lay = call(w, "ui.layout");
  REQUIRE(lay.ok);
  json rect;
  for (const json& e : lay.value["elements"])
    if (e["id"] == play) rect = e["rect"];
  REQUIRE(rect.is_array());
  const float cx = rect[0].get<float>() + 10, cy = rect[1].get<float>() + 10;
  REQUIRE(call(w, "input.inject",
               json{{"events", json::array({json{{"type", "mouse_button"}, {"button", "left"}, {"down", true}, {"x", cx}, {"y", cy}},
                                            json{{"type", "mouse_move"}, {"x", 5}, {"y", 400}, {"at", 2}},
                                            json{{"type", "mouse_button"}, {"button", "left"}, {"down", false}, {"at", 3}}})}})
              .ok);
  w.step();
  CHECK(w.scene().find(play)->ui_button->pressed);
  for (int i = 0; i < 4; ++i) w.step();
  CHECK(w.scene().find(score)->ui_text->text == t);  // unchanged

  // A disabled button never clicks.
  REQUIRE(call(w, "ui.click", json{{"id", quit}}).ok);
  for (int i = 0; i < 3; ++i) w.step();
  CHECK(w.scene().find(score)->ui_text->text == t);

  // Touch: a finger that lifts on the button clicks it.
  const float tx = rect[0].get<float>() + 20, ty = rect[1].get<float>() + 20;
  REQUIRE(call(w, "input.inject",
               json{{"events", json::array({json{{"type", "touch"}, {"id", 1}, {"phase", "began"}, {"x", tx}, {"y", ty}},
                                            json{{"type", "touch"}, {"id", 1}, {"phase", "ended"}, {"x", tx}, {"y", ty}, {"at", 2}}})}})
              .ok);
  for (int i = 0; i < 4; ++i) w.step();
  CHECK(w.scene().find(score)->ui_text->text.find("2 (Play)") != std::string::npos);
}

TEST_CASE("ui_add_command_creates_and_undoes") {
  World w;
  TempCopy p(kDemo);
  std::string err;
  REQUIRE(w.open(p.path, err));
  const Result r = call(w, "ui.add", json{{"kind", "button"}, {"name", "Ok"}, {"text", "OK"}, {"anchor", {0.5, 0.5}},
                                          {"pivot", {0.5, 0.5}}, {"size", {120, 40}}, {"parent", 0}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const EntityId id = r.value["id"].get<EntityId>();
  const Entity* e = w.scene().find(id);
  REQUIRE(e);
  CHECK(e->ui_button->text == "OK");
  CHECK(e->ui_rect->size.x == 120.0f);
  const Result hit = call(w, "ui.hit", json{{"x", 640}, {"y", 360}});
  CHECK(hit.value["button"] == id);
  const Result panel = call(w, "ui.add", json{{"kind", "panel"}, {"layout", "vertical"}, {"padding", 6}, {"spacing", 2}});
  REQUIRE(panel.ok);
  CHECK(w.scene().find(panel.value["id"].get<EntityId>())->ui_layout->padding.y == 6.0f);
  REQUIRE(call(w, "journal.undo").ok);
  REQUIRE(call(w, "journal.undo").ok);
  CHECK(w.scene().find(id) == nullptr);
  const Result m = call(w, "ui.measure_text", json{{"text", "Привет"}, {"size", 20}});
  REQUIRE(m.ok);
  CHECK(m.value["width"].get<float>() > 40.0f);
  CHECK(m.value["lines"] == 1);
}

TEST_CASE("ui_text_in_kinex_shot_png") {
  ShotOptions o;
  o.steps = 5;
  o.validation = true;
  ShotResult r;
  std::string err;
  REQUIRE_MESSAGE(render_shot(kDemo, o, r, err), err);
  CHECK(r.validation_errors == 0);
  CHECK(r.script_errors.empty());
  const fs::path out = fs::temp_directory_path() / "kinex_ui_demo_shot.png";
  REQUIRE(write_png(out, r.rgba, r.width, r.height, err));
  MESSAGE("UI demo frame: " << out.string());
  auto px = [&](int x, int y) { return &r.rgba[(std::size_t(y) * std::size_t(r.width) + std::size_t(x)) * 4]; };
  // The top bar (dark panel) has white text in its left part: bright and dark pixels both.
  int bright = 0, dark = 0;
  for (int y = 10; y < 40; ++y)
    for (int x = 16; x < 220; ++x) (px(x, y)[0] > 200 && px(x, y)[1] > 200 ? bright : dark)++;
  CHECK(bright > 150);
  CHECK(dark > 1500);
  // World text (yellowish) around the sign.
  int yellow = 0;
  for (int y = 360; y < 470; ++y)
    for (int x = 660; x < 980; ++x) yellow += px(x, y)[0] > 200 && px(x, y)[1] > 180 && px(x, y)[2] < 190;
  CHECK(yellow > 300);
  // A button background where the menu is.
  const auto* b = px(1056, 58);
  CHECK(b[2] > b[0]);  // bluish grey
}

TEST_CASE("text_glyphs_batch_and_gpu_time_1080p") {
  Renderer2D rr;
  std::string err;
  REQUIRE_MESSAGE(rr.init_headless(false, err), err);
  auto light = make_light2d("raypath", rr);
  Frame2D base;
  base.view.view_height = 10;
  for (int i = 0; i < 50; ++i) {  // a few sprites underneath
    SpriteDraw s;
    s.pos = {float(i % 10) - 5, float(i / 10) - 2};
    s.size = {0.8f, 0.8f};
    base.sprites.push_back(s);
  }
  Frame2D text = base;
  // 2,000 glyphs: 25 lines of 80 characters, Latin and Cyrillic, in the UI layer.
  std::string line;
  for (int i = 0; i < 80; ++i) line += (i % 2) ? "Ж" : "a";
  for (int i = 0; i < 25; ++i) append_ui_label(text, line, 10, 10 + 40.0f * float(i), 22, {1, 1, 1, 1});
  std::size_t glyphs = 0;
  for (const SpriteDraw& s : text.ui) glyphs += s.sdf;
  CHECK(glyphs == 2000);
  std::vector<std::uint8_t> rgba;
  auto gpu = [&](const Frame2D& f) {
    std::vector<double> ms;
    for (int i = 0; i < 30; ++i) {
      REQUIRE(rr.render_offscreen(f, 1920, 1080, rgba));
      if (i >= 5) ms.push_back(rr.frame_stats().gpu_ms);
    }
    std::sort(ms.begin(), ms.end());
    return ms[ms.size() / 2];
  };
  const double t_base = gpu(base);
  const double t_text = gpu(text);
  // Labels + backdrops share the atlas texture: the whole UI layer is one draw.
  CHECK(rr.frame_stats().draws == 2);  // sprites (white) + UI (atlas)
  const double cost = t_text - t_base;
  MESSAGE("1080p GPU median: base " << t_base << " ms, with 2000 glyphs " << t_text << " ms, glyph cost " << cost
                                    << " ms");
  std::printf("text_perf: base %.4f ms, 2000 glyphs %.4f ms, cost %.4f ms (1920x1080)\n", t_base, t_text, cost);
  if (t_base > 0) CHECK(cost < 0.3);
  light.reset();
  rr.shutdown();
}

TEST_CASE("sim_slowed_overlay_has_every_cyrillic_glyph") {
  const text::FontAtlas& f = text::default_font();
  const std::vector<int> cps = text::utf8_decode(kSimSlowedText);
  int visible = 0, cyrillic = 0;
  for (int cp : cps) {
    CHECK_MESSAGE(f.has(cp), "no glyph for U+" << std::hex << cp);
    visible += cp != ' ';
    cyrillic += cp >= 0x400 && cp <= 0x45F;
  }
  CHECK(cyrillic == 71);
  for (const auto& [w, h] : {std::pair{1920, 1080}, std::pair{1280, 720}, std::pair{3840, 2160}, std::pair{480, 800}}) {
    Frame2D fr;
    append_sim_slowed_overlay(fr, w, h);
    REQUIRE(fr.ui.size() == std::size_t(visible) + 1);  // backing + one quad per visible character
    const SpriteDraw& back = fr.ui[0];
    CHECK_FALSE(back.sdf);
    CHECK(back.color.w > 0.3f);
    CHECK(back.color.w < 0.9f);  // semi-transparent
    const float bx1 = back.pos.x + back.size.x * 0.5f, by0 = back.pos.y - back.size.y * 0.5f;
    CHECK(bx1 < float(w));
    CHECK(bx1 > float(w) - 0.03f * float(w) - 20.0f);  // small margin at the right edge
    CHECK(by0 > 0.0f);
    CHECK(by0 < 0.03f * float(h) + 10.0f);  // and at the top
    for (std::size_t i = 1; i < fr.ui.size(); ++i) {
      const SpriteDraw& g = fr.ui[i];
      CHECK(g.sdf);
      CHECK(g.image == text::font_texture_key(""));
      CHECK(g.pos.x - g.size.x * 0.5f >= back.pos.x - back.size.x * 0.5f);  // inside the backing
      CHECK(g.pos.x + g.size.x * 0.5f <= bx1);
      CHECK(g.pos.y + g.size.y * 0.5f <= back.pos.y + back.size.y * 0.5f);
    }
    if (w == 1920) {
      CHECK(sim_slowed_text_px(h) == doctest::Approx(19.0f));
      CHECK(back.size.y < 40.0f);  // one line at 1080p
      CHECK(back.pos.x - back.size.x * 0.5f > 960.0f);  // right half
    }
  }
}

TEST_CASE("sim_slowed_overlay_renders_top_right_png") {
  // A real game frame (the sandbox: sand/water cells; the UI demo without D3 Physics) with and
  // without the notice, rendered headless at 1080p.
  World world;
  std::string err;
  if (!world.open(fs::path(KINEX_SOURCE_DIR) / "templates" / "sandbox", err)) REQUIRE_MESSAGE(world.open(kDemo, err), err);
  for (int i = 0; i < 30; ++i) world.step();
  Renderer2D rr;
  REQUIRE_MESSAGE(rr.init_headless(false, err), err);
  auto light = make_light2d("g2d", rr);
  constexpr int W = 1920, H = 1080;
  Frame2D f;
  world.build_frame(f, *light, W, H, &rr, true);
  std::vector<std::uint8_t> plain, rgba;
  REQUIRE(rr.render_offscreen(f, W, H, plain));
  const std::size_t game_ui = f.ui.size();
  append_sim_slowed_overlay(f, W, H);
  REQUIRE(f.ui.size() > game_ui + 1);
  const SpriteDraw back = f.ui[game_ui];
  REQUIRE(rr.render_offscreen(f, W, H, rgba));
  const char* dir = std::getenv("KINEX_TEST_PNG_DIR");
  const fs::path out = (dir && *dir ? fs::path(dir) : fs::temp_directory_path()) / "kinex_sim_slowed_overlay.png";
  REQUIRE(write_png(out, rgba, W, H, err));
  MESSAGE("slowdown notice frame: " << out.string());
  // Inside the backing: warm-white glyph pixels, and the rest darker than the game alone.
  const int x0 = int(back.pos.x - back.size.x * 0.5f) + 1, x1 = int(back.pos.x + back.size.x * 0.5f) - 1;
  const int y0 = int(back.pos.y - back.size.y * 0.5f) + 1, y1 = int(back.pos.y + back.size.y * 0.5f) - 1;
  CHECK(x0 > W / 2);
  CHECK(y0 < 40);
  CHECK(x1 > W - 60);
  int text_px = 0, darker = 0, other = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) {
      const std::size_t i = (std::size_t(y) * W + std::size_t(x)) * 4;
      if (rgba[i] > 220 && rgba[i + 1] > 205 && rgba[i + 2] > 160) {
        ++text_px;
        continue;
      }
      ++other;
      const int now = rgba[i] + rgba[i + 1] + rgba[i + 2], before = plain[i] + plain[i + 1] + plain[i + 2];
      darker += now < before || before < 60;  // darkened (or already near black)
    }
  CHECK(text_px > 1500);
  CHECK(darker > other * 9 / 10);
  // Outside the backing the frame is unchanged.
  int changed = 0;
  for (int y = 0; y < H; y += 3)
    for (int x = 0; x < W; x += 3) {
      if (x >= x0 - 2 && x <= x1 + 2 && y >= y0 - 2 && y <= y1 + 2) continue;
      const std::size_t i = (std::size_t(y) * W + std::size_t(x)) * 4;
      changed += rgba[i] != plain[i] || rgba[i + 1] != plain[i + 1] || rgba[i + 2] != plain[i + 2];
    }
  CHECK(changed < (W / 3) * (H / 3) / 100);  // (a light backend may vary a little between renders)
  light.reset();
  rr.shutdown();
}

TEST_CASE("mcp_screenshot_labels_are_text") {
  World w;
  std::string err;
  REQUIRE(w.open(fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty", err));
  SceneShooter shooter;
  ShotOptions o;
  o.width = 960;
  o.height = 540;
  o.light = "raypath";
  FrameOptions fo;
  fo.labels = true;
  ShotResult r;
  REQUIRE_MESSAGE(shooter.shoot(w.scene(), w.project().dir, o, fo, r, err), err);
  const fs::path out = fs::temp_directory_path() / "kinex_labels_shot.png";
  REQUIRE(write_png(out, r.rgba, r.width, r.height, err));
  MESSAGE("labels frame: " << out.string());
  // Label text is light yellow on a dark backdrop next to each marker: count such pixels.
  int label_px = 0;
  for (std::size_t i = 0; i < r.rgba.size(); i += 4)
    label_px += r.rgba[i] > 220 && r.rgba[i + 1] > 200 && r.rgba[i + 2] > 90 && r.rgba[i + 2] < 160;
  CHECK(label_px > 300);
}
