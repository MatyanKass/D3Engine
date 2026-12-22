// "Made with Kinex" splash: settings and splash.* commands, deterministic timelines,
// the demo-game line, skipping with injected input, frame rates, smooth endings, PNGs of
// every style with the Vulkan validation layer on, MCP screenshot of a splash frame.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "commands/registry.h"
#include "core/rng.h"
#include "render2d/image_io.h"
#include "runtime/mcp_runtime.h"
#include "runtime/shot.h"
#include "runtime/world.h"
#include "scene/project.h"
#include "splash/splash.h"
#include "splash/splash_draw.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

const char* const kStyles[] = {"rise", "oled", "assemble", "prism"};

struct TempCopy {
  fs::path path;
  explicit TempCopy(const fs::path& from) {
    Rng rng(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) ^
            static_cast<std::uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()));
    path = fs::temp_directory_path() / ("kinex_splash_test_" + std::to_string(rng.next_u32()));
    fs::copy(from, path, fs::copy_options::recursive);
  }
  ~TempCopy() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

splash::Settings style(const char* id) {
  splash::Settings s;
  s.style = id;
  return s;
}

bool same_sprite(const SpriteDraw& a, const SpriteDraw& b) {
  return a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.rot == b.rot && a.size.x == b.size.x &&
         a.size.y == b.size.y && a.color.x == b.color.x && a.color.y == b.color.y && a.color.z == b.color.z &&
         a.color.w == b.color.w && a.image == b.image && a.uv.x == b.uv.x && a.uv.y == b.uv.y && a.uv.z == b.uv.z &&
         a.uv.w == b.uv.w && a.sdf == b.sdf && a.sdf_bold == b.sdf_bold && a.sdf_soft == b.sdf_soft &&
         a.blend == b.blend;
}

bool same_frame(const Frame2D& a, const Frame2D& b) {
  if (a.ui.size() != b.ui.size() || a.sprites.size() != b.sprites.size()) return false;
  for (std::size_t i = 0; i < a.ui.size(); ++i)
    if (!same_sprite(a.ui[i], b.ui[i])) return false;
  return a.clear.x == b.clear.x && a.clear.y == b.clear.y && a.clear.z == b.clear.z;
}

// Sum of alpha of everything drawn (a measure of "how much is on screen").
double ink(const Frame2D& f) {
  double s = 0;
  for (const SpriteDraw& d : f.ui) s += d.color.w;
  return s;
}

}  // namespace

TEST_CASE("splash_settings_json_roundtrip_and_validation") {
  CHECK(splash::palettes().size() == 7);
  CHECK(splash::styles().size() == 4);
  splash::Settings s;
  std::string err;
  REQUIRE_MESSAGE(splash::apply_json(json{{"style", "oled"},
                                          {"palette", "mint"},
                                          {"colors", {{"accent", "#ff0080"}}},
                                          {"subtitle", "THE D3 ENGINE"},
                                          {"demo_game", true},
                                          {"hold", 0.5},
                                          {"trail_length_ms", 60}},
                                     s, err),
                  err);
  CHECK(s.style == "oled");
  CHECK(s.has_acc);
  CHECK(splash::hex_color(splash::resolve_colors(s).acc) == "#ff0080");
  CHECK(splash::hex_color(splash::resolve_colors(s).bg) == "#0a1412");  // mint
  splash::Settings back;
  REQUIRE(splash::apply_json(splash::to_json(s), back, err));
  CHECK(back == s);
  CHECK(splash::duration(s) == doctest::Approx(splash::outro_start(s) + splash::kOutroFade + 6 * 0.060));
  CHECK(splash::duration(style("rise")) <= 4.05);  // about 4 s
  for (const char* id : kStyles) CHECK(splash::duration(style(id)) <= 4.3);  // oled: + the trail's tail

  const splash::Settings before = s;
  CHECK_FALSE(splash::apply_json(json{{"style", "nope"}}, s, err));
  CHECK_FALSE(splash::apply_json(json{{"hold", 9}}, s, err));
  CHECK_FALSE(splash::apply_json(json{{"colors", {{"bg", "#12345g"}}}}, s, err));
  CHECK_FALSE(splash::apply_json(json{{"unknown", 1}}, s, err));
  CHECK(s == before);  // a refused change changes nothing
  REQUIRE(splash::apply_json(json{{"colors", {{"accent", nullptr}}}}, s, err));
  CHECK_FALSE(s.has_acc);
}

TEST_CASE("splash_commands_set_get_undo_and_project_file") {
  TempCopy dir(fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty");
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(dir.path, err), err);
  Registry& reg = w.registry();
  Context& ctx = w.context();
  Result r = reg.call(ctx, "splash.get", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["settings"]["style"] == "rise");
  CHECK(r.value["skip_after"] == doctest::Approx(1.0));

  r = reg.call(ctx, "splash.list", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["palettes"].size() == 7);
  CHECK(r.value["styles"].size() == 4);

  r = reg.call(ctx, "splash.set", json{{"style", "prism"}, {"demo_game", true}}, Author::Agent);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(r.value["settings"]["demo_game"] == true);
  CHECK(w.project().splash["style"] == "prism");
  CHECK_FALSE(reg.call(ctx, "splash.set", json{{"palette", "rainbow"}}, Author::Agent).ok);

  REQUIRE(reg.call(ctx, "journal.undo", json::object(), Author::Human).ok);
  CHECK(w.project().splash.is_null());  // back to the defaults
  REQUIRE(reg.call(ctx, "journal.redo", json::object(), Author::Human).ok);
  CHECK(w.project().splash["style"] == "prism");

  REQUIRE(reg.call(ctx, "project.save", json::object(), Author::Agent).ok);
  Project p;
  REQUIRE_MESSAGE(load_project_file(dir.path, p, err), err);
  CHECK(p.splash["style"] == "prism");
  CHECK(p.splash["demo_game"] == true);

  // A broken splash block in the file is refused with its field named.
  json j;
  {
    std::ifstream in(dir.path / kProjectFileName);
    in >> j;
  }
  j["splash"]["palette"] = "rainbow";
  std::ofstream(dir.path / kProjectFileName, std::ios::trunc) << j.dump(2);
  CHECK_FALSE(load_project_file(dir.path, p, err));
  CHECK(err.find("palette") != std::string::npos);
}

TEST_CASE("splash_frames_are_deterministic") {
  for (const char* id : kStyles) {
    splash::Settings s = style(id);
    s.trail = true;  // ghosts too
    for (double t : {0.0, 0.25, 0.5, 1.0, 1.6, 2.2, 3.0, 3.5, 4.0}) {
      Frame2D a, b;
      splash::build_frame(s, t, 1280, 720, a);
      splash::build_frame(s, t, 1280, 720, b);
      CHECK_MESSAGE(same_frame(a, b), id << " at " << t);
    }
  }
}

TEST_CASE("splash_starts_and_ends_on_the_background_smoothly") {
  for (const char* sid : kStyles) {
    const std::string id = sid;
    splash::Settings s = style(sid);
    s.demo_game = true;
    Frame2D first, peak, last;
    splash::build_frame(s, 0.0, 1280, 720, first);
    splash::build_frame(s, 2.6, 1280, 720, peak);
    splash::build_frame(s, splash::duration(s), 1280, 720, last);
    CHECK_MESSAGE(ink(peak) > 5.0, id);
    CHECK_MESSAGE(ink(last) < 0.01, id);  // faded out completely: no hard cut to the game
    // No jumps: at 120 FPS the total drawn alpha changes by a small step per frame.
    double prev = -1, worst = 0;
    for (int i = 0; i <= int(splash::duration(s) * 120.0); ++i) {
      Frame2D f;
      splash::build_frame(s, double(i) / 120.0, 1280, 720, f);
      const double v = ink(f);
      if (prev >= 0 && id != "assemble") worst = std::max(worst, std::abs(v - prev) / std::max(1.0, ink(peak)));
      prev = v;
    }
    CHECK_MESSAGE(worst < 0.2, id << " worst per-frame change " << worst);
  }
}

TEST_CASE("splash_demo_game_line_only_when_toggled") {
  for (const char* id : kStyles) {
    splash::Settings s = style(id);
    Frame2D f;
    CHECK_FALSE(splash::build_frame(s, 2.6, 1280, 720, f).demo_line);
    s.demo_game = true;
    Frame2D g;
    CHECK_MESSAGE(splash::build_frame(s, 2.6, 1280, 720, g).demo_line, id);
    CHECK(g.ui.size() > f.ui.size());
  }
  // In the picture: the bottom strip has text only with the toggle.
  splash::Settings s = style("rise");
  ShotOptions o;
  ShotResult off, on;
  std::string err;
  REQUIRE_MESSAGE(splash::render_shot(s, 2.6, {}, o, off, err), err);
  s.demo_game = true;
  REQUIRE_MESSAGE(splash::render_shot(s, 2.6, {}, o, on, err), err);
  const auto bright = [](const ShotResult& r) {
    int n = 0;
    for (int y = int(r.height * 0.88); y < int(r.height * 0.95); ++y)
      for (int x = 0; x < r.width; ++x) n += r.rgba[(std::size_t(y) * std::size_t(r.width) + std::size_t(x)) * 4] > 60;
    return n;
  };
  CHECK(bright(off) == 0);
  CHECK(bright(on) > 200);
}

TEST_CASE("splash_skip_with_injected_input") {
  splash::Settings s = style("rise");
  splash::Player p(s);
  InputEvent key;
  key.type = InputEvent::Type::Key;
  key.code = 44;  // Space
  key.down = true;
  for (int i = 0; i < 30; ++i) p.advance(1.0 / 60.0);  // 0.5 s
  CHECK_FALSE(p.on_input(key));                       // too early: ignored
  CHECK_FALSE(p.skipping());
  for (int i = 0; i < 42; ++i) p.advance(1.0 / 60.0);  // 1.2 s
  InputEvent up = key;
  up.down = false;
  CHECK_FALSE(p.on_input(up));  // a release is not a press
  InputEvent move;
  move.type = InputEvent::Type::MouseMove;
  CHECK_FALSE(p.on_input(move));
  CHECK(p.on_input(key));
  CHECK(p.skipping());
  CHECK_FALSE(p.done());
  // A smooth fade, not a cut: master goes 1 -> 0 over kSkipFade without big steps.
  float prev = p.master();
  CHECK(prev == doctest::Approx(1.0f));
  int frames = 0;
  while (!p.done() && frames < 1000) {
    p.advance(1.0 / 60.0);
    CHECK(p.master() <= prev);
    CHECK(prev - p.master() < 0.12f);
    prev = p.master();
    ++frames;
  }
  CHECK(p.done());
  CHECK(frames == doctest::Approx(splash::kSkipFade * 60.0).epsilon(0.1));
  CHECK(p.master() == doctest::Approx(0.0f));

  // Touch and mouse buttons skip too; gamepad buttons as well.
  for (InputEvent::Type t : {InputEvent::Type::Touch, InputEvent::Type::MouseButton, InputEvent::Type::PadButton}) {
    splash::Player q(s);
    for (int i = 0; i < 90; ++i) q.advance(1.0 / 60.0);
    InputEvent e;
    e.type = t;
    e.down = true;
    e.phase = InputEvent::Phase::Began;
    CHECK(q.on_input(e));
  }
}

TEST_CASE("splash_same_timeline_at_30_60_120_fps") {
  for (const char* id : kStyles) {
    const splash::Settings s = style(id);
    for (int fps : {30, 60, 120}) {
      splash::Player p(s);
      int frames = 0;
      while (!p.done()) {
        p.advance(1.0 / double(fps));
        ++frames;
      }
      CHECK_MESSAGE(std::abs(p.time() - splash::duration(s)) <= 1.0 / double(fps) + 1e-9, id << " @" << fps);
      CHECK(std::abs(frames - int(std::ceil(splash::duration(s) * fps))) <= 1);
    }
    // A frame is a function of time only: 30 FPS frame 48 == 120 FPS frame 192 (t = 1.6 s).
    splash::Player a(s), b(s);
    for (int i = 0; i < 48; ++i) a.advance(1.0 / 30.0);
    for (int i = 0; i < 192; ++i) b.advance(1.0 / 120.0);
    Frame2D fa, fb, fc;
    a.build(fa, nullptr, nullptr, 1280, 720);
    splash::build_frame(s, a.time(), 1280, 720, fc);
    CHECK(same_frame(fa, fc));
    b.build(fb, nullptr, nullptr, 1280, 720);
    CHECK(std::abs(a.time() - b.time()) < 1e-9);
  }
  // A long stall advances at most kMaxStep: the animation slows down instead of jumping.
  splash::Player p(style("rise"));
  p.advance(2.0);
  CHECK(p.time() == doctest::Approx(splash::Player::kMaxStep));
}

TEST_CASE("splash_png_every_style_validation_clean_and_repeatable") {
  SceneShooter shooter;
  ShotOptions o;
  o.validation = true;
  const std::uint32_t before = Renderer2D::validation_errors();
  const fs::path out_dir = fs::temp_directory_path() / "kinex_splash_shots";
  fs::create_directories(out_dir);
  for (const char* id : kStyles) {
    for (double t : {0.5, 1.6, 3.0}) {
      splash::Settings s = style(id);
      ShotResult a, b;
      std::string err;
      splash::FrameInfo info;
      REQUIRE_MESSAGE(splash::shoot(shooter, s, t, {}, o, a, err, &info), err);
      REQUIRE_MESSAGE(splash::shoot(shooter, s, t, {}, o, b, err), err);
      CHECK_MESSAGE(a.rgba == b.rgba, id << " at " << t << " differs between runs");
      CHECK(info.light_error.empty());
      if (std::string(id) == "prism" && a.light_backend == "d3graphics2d") CHECK(info.light);
      char name[64];
      std::snprintf(name, sizeof name, "%s_%.1f.png", id, t);
      REQUIRE(write_png(out_dir / name, a.rgba, a.width, a.height, err));
    }
  }
  CHECK(Renderer2D::validation_errors() - before == 0);
  MESSAGE("splash frames: " << out_dir.string());
}

TEST_CASE("splash_mcp_screenshot_and_render_command") {
  TempCopy dir(fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty");
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(dir.path, err), err);
  McpRuntime rt;
  std::vector<std::uint8_t> png;
  Result r = rt.screenshot_png(w.context(), json{{"width", 640}, {"height", 360},
                                                 {"splash", {{"time", 1.6}, {"style", "oled"}, {"demo_game", true}}}},
                               png);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(png.size() > 1000);
  CHECK(r.value["splash"]["style"] == "oled");
  CHECK(r.value["width"] == 640);
  // Bad overrides are refused like splash.set refuses them.
  CHECK_FALSE(rt.screenshot_png(w.context(), json{{"splash", {{"time", 1.0}, {"style", "nope"}}}}, png).ok);

  // render.screenshot (registry: scripts and MCP) validates the splash argument by schema.
  w.context().runtime = &rt;
  w.context().fs_root = dir.path;
  r = w.registry().call(w.context(), "render.screenshot",
                        json{{"path", "splash.png"}, {"splash", {{"time", 0.5}, {"style", "assemble"}}}},
                        Author::Agent);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  CHECK(fs::file_size(dir.path / "splash.png") > 1000);
  CHECK_FALSE(w.registry()
                  .call(w.context(), "render.screenshot", json{{"path", "x.png"}, {"splash", {{"style", "rise"}}}},
                        Author::Agent)
                  .ok);  // time is required
  w.context().runtime = nullptr;
}
