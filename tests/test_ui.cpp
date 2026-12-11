// UI: layout math, button clicks through injected input, ui.* commands, text in a
// `kinex shot` frame, glyph batching and GPU cost at 1080p.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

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
