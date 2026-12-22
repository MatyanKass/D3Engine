#include <doctest/doctest.h>

#include <random>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "core/log.h"
#include "core/hash.h"
#include "d3/graphics/vk_context.h"
#include "platform/window_sdl.h"
#include "render2d/image_io.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/shot.h"
#include "runtime/world.h"

namespace fs = std::filesystem;
using namespace d3;

namespace {

const fs::path kTemplate = fs::path(KINEX_SOURCE_DIR) / "templates" / "2d-empty";

// Pixel at world-ish position: (x, y) in pixels from the top-left.
const std::uint8_t* px(const ShotResult& r, int x, int y) { return &r.rgba[(size_t(y) * size_t(r.width) + size_t(x)) * 4]; }

}  // namespace

TEST_CASE("template_world_opens_and_simulates") {
  World w;
  std::string err;
  REQUIRE_MESSAGE(w.open(kTemplate, err), err);
  CHECK(w.physics().body_count() == 5);  // floor, box, box 2, ball, glass block (static)
  CHECK(w.scripts().script_count() == 1);
  vec2 p0{}, v{};
  float rot = 0;
  REQUIRE(w.physics().body_state(3, p0, rot, v));
  for (int i = 0; i < 120; ++i) w.step();
  CHECK(w.scripts().errors().empty());
  // The box script hopped after 1 s (impulse via kinex.physics.apply_impulse) and turned red on touch.
  const Sprite& sp = *w.scene().find(3)->sprite;
  CHECK(sp.tint.y < 0.3f);
  bool by_script = false;
  for (const auto& e : w.context().journal->entries())
    if (e.command == "physics.apply_impulse" && e.author == Author::Script && e.ok) by_script = true;
  CHECK(by_script);
}

TEST_CASE("light_path_mirror_and_glass") {
  Light2DScene ls;
  // 45-degree mirror at x=5: a ray going +x turns to -y.
  LightSurface2 m;
  m.kind = LightSurface2::Mirror;
  m.a = {4.0f, 1.0f};
  m.b = {6.0f, -1.0f};
  m.normal = {-0.70710678f, -0.70710678f};
  ls.surfaces.push_back(m);
  auto path = trace_light_path(ls, {0, 0}, {1, 0}, 4, 20.0f);
  REQUIRE(path.size() >= 3);
  CHECK(path[1].p.x == doctest::Approx(5.0f).epsilon(1e-3));
  CHECK(path[2].p.x == doctest::Approx(5.0f).epsilon(1e-3));
  CHECK(path[2].p.y < -5.0f);

  // Grazing a vertex / running along an edge: finite numbers, no leak.
  Light2DScene g;
  const vec2 sq[4] = {{1, -1}, {3, -1}, {3, 1}, {1, 1}};
  for (int i = 0; i < 4; ++i) {
    LightSurface2 s;
    s.kind = LightSurface2::Glass;
    s.a = sq[i];
    s.b = sq[(i + 1) % 4];
    s.normal = {s.b.y - s.a.y, -(s.b.x - s.a.x)};
    g.surfaces.push_back(s);
  }
  for (const vec2 dir : {vec2{1, 0}, vec2{1, 1}, vec2{1, -1e-7f}}) {
    for (const vec2 o : {vec2{0, 1}, vec2{0, -1}, vec2{0, 0}, vec2{0, 2}}) {
      const auto p = trace_light_path(g, o, dir, 16, 50.0f);
      for (const auto& q : p) CHECK((std::isfinite(q.p.x) && std::isfinite(q.p.y)));
    }
  }
}

namespace {

Light2DScene square_scene(LightSurface2::Kind kind, vec2 lo, vec2 hi, float ior = 1.5f) {
  Light2DScene ls;
  const vec2 sq[4] = {{lo.x, lo.y}, {hi.x, lo.y}, {hi.x, hi.y}, {lo.x, hi.y}};  // CCW
  for (int i = 0; i < 4; ++i) {
    LightSurface2 s;
    s.kind = kind;
    s.a = sq[i];
    s.b = sq[(i + 1) % 4];
    s.normal = {s.b.y - s.a.y, -(s.b.x - s.a.x)};  // outward for CCW
    s.ior = ior;
    ls.surfaces.push_back(s);
  }
  return ls;
}

bool finite(vec2 p) { return std::isfinite(p.x) && std::isfinite(p.y); }

}  // namespace

// Review Focus 1 (engine side; d3graphics2d has its own): rays aimed exactly at
// polygon vertices or running along edges give finite numbers and do not slip
// through a closed wall between two edges.
TEST_CASE("light2d_grazing_vertex_no_nan") {
  const Light2DScene solid = square_scene(LightSurface2::Solid, {1, -1}, {3, 1});
  const vec2 corners[4] = {{1, -1}, {3, -1}, {3, 1}, {1, 1}};
  int checked = 0;
  for (const vec2 c : corners) {
    for (const vec2 o : {vec2{-2, 0}, vec2{-2, -3}, vec2{-2, 3}, vec2{2, -4}, vec2{2, 4}, vec2{6, 0}, vec2{6, 3}}) {
      const vec2 d{c.x - o.x, c.y - o.y};
      const auto path = trace_light_path(solid, o, d, 8, 50.0f);
      REQUIRE(path.size() >= 2);
      for (const auto& q : path) CHECK(finite(q.p));
      // The ray stops at the square: never beyond the vertex it was aimed at.
      const vec2 end = path.back().p;
      const float along = (end.x - o.x) * d.x + (end.y - o.y) * d.y;
      CHECK_MESSAGE(along <= d.x * d.x + d.y * d.y + 1e-3f, "leaked past vertex (", c.x, ",", c.y, ") from (", o.x,
                    ",", o.y, ")");
      ++checked;
    }
  }
  CHECK(checked == 28);

  // Glass: along edges, into vertices, nearly parallel; the backend's sprites stay finite too.
  Light2DScene glass = square_scene(LightSurface2::Glass, {1, -1}, {3, 1});
  for (const vec2 dir : {vec2{1, 0}, vec2{1, 1}, vec2{1, -1}, vec2{1, -1e-7f}, vec2{0, 1}}) {
    for (const vec2 o : {vec2{0, 1}, vec2{0, -1}, vec2{0, 0}, vec2{1, -2}, vec2{3, -2}}) {
      for (const auto& q : trace_light_path(glass, o, dir, 16, 50.0f)) CHECK(finite(q.p));
      LightSource2 l;
      l.kind = LightSource2::Beam;
      l.pos = o;
      l.dir = dir;
      glass.lights = {l};
      auto backend = make_light2d_raypath();
      backend->set_scene(glass);
      std::vector<SpriteDraw> overlay;
      LightFrame f;
      f.overlay = &overlay;
      backend->render(f);
      for (const SpriteDraw& sd : overlay) {
        CHECK(finite(sd.pos));
        CHECK(std::isfinite(sd.rot));
        CHECK((std::isfinite(sd.size.x) && std::isfinite(sd.size.y)));
      }
    }
  }
}

// Review Focus 2 (engine side): total internal reflection and glass inside glass
// (a glass letter in a glass block, ray starting inside): the ray stays trapped
// where TIR says so, numbers stay finite, and the drawn energy never grows.
TEST_CASE("light2d_tir_energy_conserved") {
  // 45 degrees inside n=1.5 glass is past the critical angle (41.8): trapped.
  const Light2DScene block = square_scene(LightSurface2::Glass, {-1, -1}, {1, 1});
  const auto path = trace_light_path(block, {0, 0.25f}, {1, 1}, 16, 200.0f);
  CHECK(path.size() == 18);  // origin + 17 hits (16 bounces), none of them escapes
  for (const auto& q : path) {
    CHECK(finite(q.p));
    CHECK(std::fabs(q.p.x) <= 1.0f + 1e-3f);
    CHECK(std::fabs(q.p.y) <= 1.0f + 1e-3f);
  }
  // Below the critical angle the ray leaves.
  const auto out = trace_light_path(block, {0, 0}, {1, 0.3f}, 16, 50.0f);
  CHECK(std::fabs(out.back().p.x) > 5.0f);

  // Glass letter inside a glass block (n 1.5 inside n 1.5 / 1.9), beams from inside and outside.
  for (const float inner_ior : {1.5f, 1.9f}) {
    Light2DScene g = square_scene(LightSurface2::Glass, {-2, -2}, {2, 2});
    const Light2DScene letter = square_scene(LightSurface2::Glass, {-0.5f, -0.5f}, {0.5f, 0.5f}, inner_ior);
    g.surfaces.insert(g.surfaces.end(), letter.surfaces.begin(), letter.surfaces.end());
    for (const vec2 o : {vec2{0, 0}, vec2{-1.5f, 0.1f}, vec2{-4, 0.3f}}) {
      for (const vec2 dir : {vec2{1, 0.2f}, vec2{1, 1}, vec2{0.3f, 1}, vec2{1, -0.7f}}) {
        LightSource2 l;
        l.kind = LightSource2::Beam;
        l.pos = o;
        l.dir = dir;
        l.power = 4.0f;  // max: any growth would show above the source alpha
        g.lights = {l};
        auto backend = make_light2d_raypath();
        backend->set_scene(g);
        std::vector<SpriteDraw> overlay;
        LightFrame f;
        f.overlay = &overlay;
        backend->render(f);
        // Beam segments: halo then core per path segment; the core alpha never increases.
        float last_core = 2.0f;
        for (const SpriteDraw& sd : overlay) {
          CHECK(finite(sd.pos));
          CHECK(sd.color.w <= 1.0f);
          CHECK(sd.color.w >= 0.0f);
          if (sd.image == "builtin:beam" && sd.color.w > 0.5f) {
            CHECK(sd.color.w <= last_core + 1e-6f);
            last_core = sd.color.w;
          }
        }
      }
    }
  }
}

TEST_CASE("validation_layer_is_live") {
  // Positive control: the "validation errors == 0" checks below mean something
  // only if the layer really reports errors.
  Renderer2D r;
  std::string err;
  if (!r.init_headless(true, err)) {
    MESSAGE("no Vulkan device: " << err);
    return;
  }
  const std::uint32_t before = Renderer2D::validation_errors();
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = 0;  // invalid on purpose
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VkBuffer b = VK_NULL_HANDLE;
  const VkResult res = vkCreateBuffer(r.context().device, &bci, nullptr, &b);
  if (res == VK_SUCCESS && b) vkDestroyBuffer(r.context().device, b, nullptr);
  const bool live = Renderer2D::validation_errors() > before;
  if (!live) MESSAGE("VK_LAYER_KHRONOS_validation is not installed: validation checks are vacuous here");
  CHECK(live);
}

TEST_CASE("headless_screenshot_no_window") {
  const Uint32 video_before = SDL_WasInit(SDL_INIT_VIDEO);
  ShotOptions opt;
  opt.steps = 90;
  opt.width = 640;
  opt.height = 360;
  opt.validation = true;
  ShotResult r;
  std::string err;
  const bool ok = render_shot(kTemplate, opt, r, err);
  if (!ok && err.find("Vulkan") != std::string::npos) {
    MESSAGE("no Vulkan device on this machine: " << err);
    return;
  }
  REQUIRE_MESSAGE(ok, err);
  CHECK(SDL_WasInit(SDL_INIT_VIDEO) == video_before);  // no window system touched
  CHECK(r.width == 640);
  CHECK(r.rgba.size() == size_t(640) * 360 * 4);
  CHECK(r.validation_errors == 0);
  CHECK(r.script_errors.empty());
  CHECK(r.light_backend == std::string("d3graphics2d"));  // the D3Graphics 2D light, not the stand-in
  // Background is dark; the floor (grey) is near the bottom, the beam is bright.
  const std::uint8_t* corner = px(r, 2, 2);
  CHECK(corner[0] < 40);
  int bright = 0, coloured = 0;
  for (size_t i = 0; i < r.rgba.size(); i += 4) {
    if (r.rgba[i] > 200 && r.rgba[i + 1] > 200 && r.rgba[i + 2] > 200) ++bright;
    if (r.rgba[i] > 150 && r.rgba[i + 2] < 120) ++coloured;  // orange/red box
  }
  CHECK(bright > 200);
  CHECK(coloured > 100);
  const auto png = encode_png(r.rgba, r.width, r.height);
  REQUIRE(png.size() > 8);
  CHECK(png[1] == 'P');
  CHECK(png[2] == 'N');
  CHECK(png[3] == 'G');

  // The CPU stand-in still works (fallback path).
  ShotOptions rp = opt;
  rp.light = "raypath";
  ShotResult r2;
  REQUIRE_MESSAGE(render_shot(kTemplate, rp, r2, err), err);
  CHECK(r2.validation_errors == 0);
  CHECK(r2.light_backend.find("raypath") == 0);

  // Bad sizes are errors, not crashes.
  ShotOptions bad = opt;
  bad.width = 0;
  CHECK(!render_shot(kTemplate, bad, r, err));
  CHECK(!render_shot(kTemplate / "missing", opt, r, err));
}

TEST_CASE("realtime_light_stays_on_gpu") {
  // Real time (offline = false): the d3graphics2d light is recorded into the renderer's own frame and
  // sampled in place; the picture must still show the beam, frame after frame, without validation errors.
  World world;
  std::string err;
  REQUIRE_MESSAGE(world.open(kTemplate, err), err);
  for (int i = 0; i < 30; ++i) world.step();
  Renderer2D renderer;
  if (!renderer.init_headless(true, err)) {
    MESSAGE("no Vulkan device on this machine: " << err);
    return;
  }
  renderer.set_asset_root(world.project().dir);
  const std::uint32_t errors_before = Renderer2D::validation_errors();
  {
    auto light = make_light2d("g2d", renderer);
    REQUIRE(light->name() == std::string("d3graphics2d"));
    auto lit = [](const std::vector<std::uint8_t>& rgba) {
      int n = 0;
      for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i] > 200 && rgba[i + 1] > 200 && rgba[i + 2] > 200) ++n;
      return n;
    };
    Frame2D frame;
    std::vector<std::uint8_t> a, b, dark;
    for (int i = 0; i < 3; ++i) {  // several frames: the view stays valid, the scene upload is skipped
      world.build_frame(frame, *light, 480, 270, &renderer, false);
      REQUIRE(renderer.render_offscreen(frame, 480, 270, i == 0 ? a : b));
    }
    CHECK(lit(a) > 100);
    CHECK(lit(b) == lit(a));  // same seed, same scene: the same light
    // The sprite pass alone (light quad removed) is darker: the light came from the GPU image.
    Frame2D no_light = frame;
    no_light.sprites.erase(std::remove_if(no_light.sprites.begin(), no_light.sprites.end(),
                                          [](const SpriteDraw& s) { return s.image == "light:g2d"; }),
                           no_light.sprites.end());
    REQUIRE(no_light.sprites.size() + 1 == frame.sprites.size());
    REQUIRE(renderer.render_offscreen(no_light, 480, 270, dark));
    CHECK(lit(dark) < lit(a) / 4);
    light.reset();
  }
  CHECK(Renderer2D::validation_errors() == errors_before);
  renderer.shutdown();
}

TEST_CASE("window_minimize_zero_extent") {
  WindowSDL window;
  std::string err;
  if (!window.create("kinex test", 320, 200, err)) {
    MESSAGE("no window system: " << err);
    return;
  }
  Renderer2D renderer;
  const std::uint32_t errors_before = Renderer2D::validation_errors();
  if (!renderer.init_window(window.vulkan_instance_extensions(),
                            [&](VkInstance i) { return window.create_surface(i); }, true, err)) {
    MESSAGE("no Vulkan presentation: " << err);
    return;
  }
  Frame2D frame;
  SpriteDraw s;
  s.size = {2, 2};
  frame.sprites.push_back(s);
  auto present = [&] {
    window.poll();
    int w = 0, h = 0;
    window.drawable_size(w, h);
    return renderer.present(frame, w, h);
  };
  for (int i = 0; i < 3; ++i) CHECK(present() != Renderer2D::PresentResult::Error);

  // A 0x0 drawable (what a minimized window reports) skips the frame and touches nothing.
  CHECK(renderer.present(frame, 0, 0) == Renderer2D::PresentResult::Skipped);
  CHECK(renderer.present(frame, -5, 10) == Renderer2D::PresentResult::Skipped);

  // Real minimize: frames keep going without errors or crashes.
  window.minimize();
  for (int i = 0; i < 30 && !window.minimized(); ++i) {
    window.poll();
    SDL_Delay(10);
  }
  for (int i = 0; i < 5; ++i) CHECK(present() != Renderer2D::PresentResult::Error);
  MESSAGE("window minimized by the OS: " << std::string(window.minimized() ? "yes" : "no"));
  if (window.minimized()) {
    int w = 1, h = 1;
    window.drawable_size(w, h);
    CHECK(w == 0);
    CHECK(h == 0);
  }
  window.restore();
  for (int i = 0; i < 30 && window.minimized(); ++i) {
    window.poll();
    SDL_Delay(10);
  }
  // Resize: the swapchain is recreated.
  SDL_SetWindowSize(window.handle(), 400, 260);
  for (int i = 0; i < 10; ++i) CHECK(present() != Renderer2D::PresentResult::Error);
  renderer.shutdown();
  CHECK(Renderer2D::validation_errors() == errors_before);
}

namespace {

// Scene state of a world, bit for bit: physics state hash, every transform and sprite tint
// (raw float bits), the script journal length.
std::uint64_t world_state_hash(World& w) {
  std::uint64_t h = w.physics().state_hash();
  for (const auto& [id, e] : w.scene().entities()) {
    h = hash64_append(h, &id, sizeof id);
    if (e.transform) {
      const float t[4] = {e.transform->pos.x, e.transform->pos.y, e.transform->rot, e.transform->scale.x};
      h = hash64_append(h, t, sizeof t);
    }
    if (e.sprite) {
      const float c[4] = {e.sprite->tint.x, e.sprite->tint.y, e.sprite->tint.z, e.sprite->tint.w};
      h = hash64_append(h, c, sizeof c);
    }
  }
  const std::size_t journal = w.context().journal->entries().size();
  return hash64_append(h, &journal, sizeof journal);
}

}  // namespace

TEST_CASE("scripted_world_determinism_10k_steps") {
  // Determinism under load: the template (box.luau) plus a script on two more bodies that pushes them
  // with impulses from math.sin/cos/random and recolours them, 10,000 fixed steps (2.8 min of
  // game time). Two runs from the same files must end in the same state, bit for bit.
  const fs::path dir = fs::temp_directory_path() /
                       ("kinex_determinism_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::copy(kTemplate, dir, fs::copy_options::recursive);
  {
    std::ofstream f(dir / "scripts" / "chaos.luau");
    f << R"(-- Determinism test load: impulses and tints from the step count, time and math.random.
local t, n = 0, 0
script.Touched:Connect(function(otherId, isSensor)
	kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { 0.2, (otherId % 5) / 5, 0.9, 1 } } } })
end)
kinex.Heartbeat:Connect(function(dt)
	t += dt
	n += 1
	if n % 37 == 0 then
		local x = math.sin(t * 1.7) * 1.5 + (math.random() - 0.5)
		kinex.physics.apply_impulse({ id = script.Id, impulse = { x, 2 + math.cos(t) } })
	end
	if n % 101 == 0 then
		kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { (n % 7) / 7, 0.5, math.random(), 1 } } } })
	end
end)
)";
  }
  for (const char* id : {"4", "5"}) {  // box 2 and the ball; the box keeps box.luau
    const fs::path p = dir / "scenes" / "main" / "entities" / (std::string(id) + ".json");
    std::ifstream in(p);
    nlohmann::json j = nlohmann::json::parse(in);
    in.close();
    j["components"]["Script"] = {{"file", "scripts/chaos.luau"}};
    std::ofstream(p) << j.dump(2);
  }

  const auto run = [&](std::uint64_t& mid) {
    World w;
    std::string err;
    REQUIRE_MESSAGE(w.open(dir, err), err);
    REQUIRE(w.scripts().script_count() == 3);
    for (int i = 0; i < 10000; ++i) {
      w.step();
      if (i == 4999) mid = world_state_hash(w);
    }
    CHECK(w.scripts().errors().empty());
    CHECK(w.steps() == 10000);
    return world_state_hash(w);
  };
  std::uint64_t mid_a = 0, mid_b = 0;
  const std::uint64_t a = run(mid_a);
  const std::uint64_t b = run(mid_b);
  std::fprintf(stderr, "scripted_world_determinism_10k_steps = 0x%016llx\n", static_cast<unsigned long long>(a));
  CHECK(mid_a == mid_b);
  CHECK(a == b);
  CHECK(a != mid_a);  // the world kept changing (scripts keep pushing)
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("g2d_refused_input_is_an_engine_error") {
  // Values beyond the light library's limits (here: NaN position, 65 lights > 64) are refused
  // with a message through ILight2DBackend::last_error and the log; nothing crashes, the frame
  // still renders and a valid scene afterwards clears the error.
  Renderer2D renderer;
  std::string err;
  if (!renderer.init_headless(false, err)) {
    MESSAGE("no Vulkan device on this machine: " << err);
    return;
  }
  {
    auto light = make_light2d("g2d", renderer);
    REQUIRE(light->name() == std::string("d3graphics2d"));
    Light2DScene bad;
    for (int i = 0; i < 65; ++i) {
      LightSource2 l;
      l.pos = {float(i) * 0.1f, 1.0f};
      bad.lights.push_back(l);
    }
    bad.lights[3].pos.x = std::nanf("");
    LightShape2 sh;
    sh.pts = {{0, 0}, {1, 0}, {1, 1}, {0, 1e9f}};  // beyond 1e5 m
    bad.shapes.push_back(sh);
    light->set_scene(bad);
    const std::string e = light->last_error();
    MESSAGE("refused: " << e);
    CHECK(!e.empty());
    CHECK(e.find("light") != std::string::npos);
    Frame2D frame;
    std::vector<SpriteDraw> overlay;
    LightFrame lf;
    lf.width = 320;
    lf.height = 180;
    lf.overlay = &overlay;
    lf.renderer = &renderer;
    lf.offline = true;
    light->render(lf);  // what was accepted renders; no crash
    std::vector<std::uint8_t> rgba;
    CHECK(renderer.render_offscreen(frame, 320, 180, rgba));

    Light2DScene good;
    good.lights.push_back(LightSource2{});
    light->set_scene(good);
    CHECK(light->last_error().empty());
    light.reset();
  }
  renderer.shutdown();
}

TEST_CASE("d3graphics_failures_throw_instead_of_aborting") {
  // A failed Vulkan call inside D3 Graphics used to abort() the whole process (the MCP
  // server with it). It throws now; the renderer's entry points catch it and drop the frame.
  CHECK_THROWS_AS(d3::gfx::fatal("test"), d3::gfx::FatalError);
}

TEST_CASE("renderer_drops_a_failed_frame_and_keeps_working") {
  Renderer2D r;
  std::string err;
  if (!r.init_headless(true, err)) {
    MESSAGE("no Vulkan device on this machine: " << err);
    return;
  }
  const std::uint32_t errors_before = Renderer2D::validation_errors();
  Frame2D frame;
  frame.clear = {0.2f, 0.4f, 0.6f, 1.0f};
  std::vector<std::uint8_t> good, bad, again;
  REQUIRE(r.render_offscreen(frame, 64, 32, good));
  r.debug_fail_next_frame();  // fails while the command buffer is being recorded
  CHECK_FALSE(r.render_offscreen(frame, 64, 32, bad));
  // No hang on the frame fence, the half-recorded command buffer is reused, same picture.
  REQUIRE(r.render_offscreen(frame, 64, 32, again));
  CHECK(again == good);
  CHECK(Renderer2D::validation_errors() == errors_before);
  r.shutdown();
}

TEST_CASE("kinex_run_world_reloads_an_edited_script") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("kinex_hot_" + std::to_string(std::random_device{}()));
  fs::copy(kTemplate, dir, fs::copy_options::recursive);
  {
    World w;
    std::string err;
    REQUIRE_MESSAGE(w.open(dir, err), err);
    for (int i = 0; i < 10; ++i) w.step();
    std::ofstream(dir / "scripts" / "box.luau", std::ios::binary | std::ios::trunc) << "print('hot-reload-marker-7731')\n";
    for (int i = 0; i < 40; ++i) w.step();  // the world looks at its scripts twice a second
    bool seen = false;
    for (const std::string& line : Log::recent(400)) seen = seen || line.find("hot-reload-marker-7731") != std::string::npos;
    CHECK(seen);
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("renderer_restarts_after_device_loss") {
  // Directly: a lost device is reported, and a shutdown + init brings the renderer back.
  Renderer2D r;
  std::string err;
  if (!r.init_headless(false, err)) {
    MESSAGE("no Vulkan device on this machine: " << err);
    return;
  }
  Frame2D frame;
  frame.clear = {0.5f, 0.1f, 0.1f, 1.0f};
  std::vector<std::uint8_t> good, px;
  REQUIRE(r.render_offscreen(frame, 32, 32, good));
  CHECK_FALSE(r.needs_restart());
  r.debug_lose_device();
  CHECK_FALSE(r.render_offscreen(frame, 32, 32, px));
  CHECK(r.needs_restart());
  CHECK_FALSE(r.render_offscreen(frame, 32, 32, px));  // stays dead
  r.shutdown();
  REQUIRE_MESSAGE(r.init_headless(false, err), err);
  CHECK_FALSE(r.needs_restart());
  REQUIRE(r.render_offscreen(frame, 32, 32, px));
  CHECK(px == good);
  r.shutdown();

  // Through the screenshot path (what the MCP server uses): the loss is invisible to the
  // caller, light backend and textures are rebuilt on the new device.
  World world;
  REQUIRE_MESSAGE(world.open(kTemplate, err), err);
  SceneShooter shooter;
  ShotOptions opt;
  opt.width = 320;
  opt.height = 180;
  ShotResult before, after;
  REQUIRE_MESSAGE(shooter.shoot(world.scene(), world.project().dir, opt, FrameOptions{}, before, err), err);
  shooter.renderer().debug_lose_device();
  REQUIRE_MESSAGE(shooter.shoot(world.scene(), world.project().dir, opt, FrameOptions{}, after, err), err);
  CHECK(after.rgba == before.rgba);
  CHECK(after.light_backend == before.light_backend);
}
