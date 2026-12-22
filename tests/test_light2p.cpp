// 2D+ light, CPU reference (engine/light2p): layers as slabs with depth, light
// maps, lights with a depth of their own. Spec 4.15.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>

#include "light2p/light2p.h"

using namespace d3::light2p;

namespace {

// 8 x 8 m frame around the origin, 80 x 80 pixels (0.1 m per pixel).
LayerStack frame() {
  LayerStack s;
  s.width = 80;
  s.height = 80;
  s.x0 = -4;
  s.x1 = 4;
  s.y0 = -4;
  s.y1 = 4;
  s.ambient = {0, 0, 0};
  return s;
}

// A full white receiving screen at depth z.
int screen(LayerStack& s, float z, const char* name = "Screen") {
  const int i = s.add_layer(name, z, 0.0f);
  fill_rect(s, i, -4, -4, 4, 4, {1, 1, 1});
  return i;
}

Light point(float x, float y, float z, float power = 10.0f) {
  Light g;
  g.x = x;
  g.y = y;
  g.z = z;
  g.power = power;
  g.radius = 0.0f;  // hard shadows: exact edges
  return g;
}

// Red channel of the irradiance at world (x, y).
float at(const LayerStack& s, const std::vector<float>& irr, float x, float y, int channel = 0) {
  const int i = static_cast<int>((x - s.x0) / (s.x1 - s.x0) * static_cast<float>(s.width));
  const int j = static_cast<int>((s.y1 - y) / (s.y1 - s.y0) * static_cast<float>(s.height));
  return irr[(static_cast<std::size_t>(j) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(i)) * 3 +
             static_cast<std::size_t>(channel)];
}

}  // namespace

TEST_CASE("light2p_unshadowed_falloff_matches_formula") {
  LayerStack s = frame();
  const int scr = screen(s, 2.0f);
  s.layers[static_cast<std::size_t>(scr)].facing = 0.0f;  // brightness = power / (d^2 + r0^2), r0 = 0.05
  s.lights.push_back(point(0, 0, 0, 10.0f));
  REQUIRE(s.validate() == "");
  const auto irr = light_layer(s, scr, quality_fast());
  // Pixel centers: (0.05, 0.05) and (3.05, 0.05).
  CHECK(at(s, irr, 0.05f, 0.05f) == doctest::Approx(10.0 / (0.005 + 4.0 + 0.0025)).epsilon(0.001));
  CHECK(at(s, irr, 3.05f, 0.05f) == doctest::Approx(10.0 / (3.05 * 3.05 + 0.0025 + 4.0 + 0.0025)).epsilon(0.001));

  // facing = 1: full Lambert against the layer plane, cos = dz / d.
  s.layers[static_cast<std::size_t>(scr)].facing = 1.0f;
  const auto lam = light_layer(s, scr, quality_fast());
  const double d = std::sqrt(3.05 * 3.05 + 0.05 * 0.05 + 4.0);
  CHECK(at(s, lam, 3.05f, 0.05f) / at(s, irr, 3.05f, 0.05f) == doctest::Approx(2.0 / d).epsilon(0.001));
}

TEST_CASE("light2p_shadow_edge_follows_similar_triangles") {
  // Light at z=0, a wall half-plane x<0 at z=1, screen at z=3: the shadow edge on the
  // screen is where the ray grazes the wall edge: x_screen = x_edge * (3-0)/(1-0) = 0 -> stays at 0.
  // Move the light to x=1: edge on the screen = 1 + (0-1)*3 = -2.
  LayerStack s = frame();
  const int scr = screen(s, 3.0f);
  const int wall = s.add_layer("Wall", 1.0f, 0.0f);
  fill_rect(s, wall, -4, -4, 0, 4, {0.5f, 0.5f, 0.5f});
  s.lights.push_back(point(1.0f, 0.0f, 0.0f));
  REQUIRE(s.validate() == "");
  const auto irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, -2.35f, 0.05f) == 0.0f);  // inside the shadow
  CHECK(at(s, irr, -1.65f, 0.05f) > 0.1f);   // outside: edge at -2 within a few pixels
  CHECK(at(s, irr, 3.0f, 0.05f) > 0.1f);

  // The nearer the wall is to the light, the bigger its shadow: wall at z=0.5 -> edge at 1 + (0-1)*6 = -5: all dark left of the frame.
  s.layers[static_cast<std::size_t>(wall)].z = 0.5f;
  const auto big = light_layer(s, scr, quality_fast());
  CHECK(at(s, big, -3.95f, 0.05f) > 0.0f);  // -5 is outside the frame: everything visible is lit
  // A wall behind the screen (farther than the receiver) shades nothing.
  s.layers[static_cast<std::size_t>(wall)].z = 5.0f;
  const auto none = light_layer(s, scr, quality_fast());
  CHECK(at(s, none, -2.35f, 0.05f) > 0.1f);
}

TEST_CASE("light2p_layers_hide_the_source_and_openings_let_it_out") {
  // A lamp behind a solid wall does not light the layers in front of it; a window does.
  LayerStack s = frame();
  const int scr = screen(s, 0.0f);            // the layer in front (toward the camera)
  const int wall = s.add_layer("Wall", 1.0f, 0.2f);
  fill_rect(s, wall, -4, -4, 4, 4, {0.5f, 0.5f, 0.5f});
  s.lights.push_back(point(0.0f, 0.0f, 2.0f));  // behind the wall
  REQUIRE(s.validate() == "");
  auto irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 0.05f, 0.05f) == 0.0f);
  CHECK(at(s, irr, 2.05f, 1.05f) == 0.0f);

  cut_rect(s, wall, -0.5f, -0.5f, 0.5f, 0.5f);  // a window 1 x 1 m
  irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 0.05f, 0.05f) > 0.5f);   // straight through the opening
  CHECK(at(s, irr, 0.75f, 0.05f) > 0.1f);   // the patch is wider than the window (projected x2: +-1 m)...
  CHECK(at(s, irr, 1.55f, 0.05f) == 0.0f);  // ...but ends
}

TEST_CASE("light2p_thickness_narrows_the_patch") {
  // Same window, thin and thick wall: a slanted ray that fits through a thin wall hits the
  // side of the opening in a thick one (the "tunnel").
  auto patch_at = [](float thickness, float x) {
    LayerStack s = frame();
    const int scr = screen(s, 0.0f);
    const int wall = s.add_layer("Wall", 1.0f, thickness);
    fill_rect(s, wall, -4, -4, 4, 4, {0.5f, 0.5f, 0.5f});
    cut_rect(s, wall, -0.5f, -0.5f, 0.5f, 0.5f);
    s.lights.push_back(point(0.0f, 0.0f, 2.0f));
    return at(s, light_layer(s, scr, quality_fast()), x, 0.05f);
  };
  CHECK(patch_at(0.0f, 0.85f) > 0.1f);   // thin: lit out to +-1 m
  CHECK(patch_at(1.0f, 0.85f) == 0.0f);  // 1 m thick: the patch shrinks (edge at 2/3 m)
  CHECK(patch_at(1.0f, 0.35f) > 0.1f);
}

TEST_CASE("light2p_depth_map_places_a_thing_inside_the_slab") {
  // Something that only occupies the far half of a thick layer does not stop a ray that
  // leaves the slab through its near half.
  LayerStack s = frame();
  const int scr = screen(s, -1.0f);
  const int layer = s.add_layer("Thick", 1.0f, 2.0f);  // slab z 0..2
  fill_rect(s, layer, 1.0f, -4, 2.0f, 4, {0.5f, 0.5f, 0.5f}, {}, 1.0f, 0.75f, 1.0f);  // occupies z 1.5..2 only
  Light g = point(0.0f, 0.0f, 1.0f);  // inside the slab, in front of the thing's depth
  s.lights.push_back(g);
  REQUIRE(s.validate() == "");
  // The ray to the screen at x=3 passes x=1.5 at z=0 (the near face): never reaches z 1.5..2.
  CHECK(at(s, light_layer(s, scr, quality_fast()), 3.05f, 0.05f) > 0.0f);
  // Filling the whole depth blocks it.
  fill_rect(s, layer, 1.0f, -4, 2.0f, 4, {0.5f, 0.5f, 0.5f}, {}, 1.0f, 0.0f, 1.0f);
  CHECK(at(s, light_layer(s, scr, quality_fast()), 3.05f, 0.05f) == 0.0f);
}

TEST_CASE("light2p_shadow_modes") {
  auto build = [](ShadowMode wall_mode, ShadowMode screen_mode) {
    LayerStack s = frame();
    const int scr = screen(s, 3.0f);
    s.layers[static_cast<std::size_t>(scr)].shadows = screen_mode;
    const int wall = s.add_layer("Wall", 1.0f, 0.0f);
    s.layers[static_cast<std::size_t>(wall)].shadows = wall_mode;
    fill_rect(s, wall, -4, -4, 0, 4, {0.5f, 0.5f, 0.5f});
    s.lights.push_back(point(0.0f, 0.0f, 0.0f));
    return s;
  };
  const float x = -2.05f, y = 0.05f;  // behind the wall as seen from the light
  for (ShadowMode m : {ShadowMode::CastReceive, ShadowMode::Cast}) {
    LayerStack s = build(m, ShadowMode::CastReceive);
    CHECK(at(s, light_layer(s, 0, quality_fast()), x, y) == 0.0f);  // casts
  }
  for (ShadowMode m : {ShadowMode::Receive, ShadowMode::None}) {
    LayerStack s = build(m, ShadowMode::CastReceive);
    CHECK(at(s, light_layer(s, 0, quality_fast()), x, y) > 0.1f);  // light passes through completely
  }
  for (ShadowMode m : {ShadowMode::Cast, ShadowMode::None}) {
    LayerStack s = build(ShadowMode::CastReceive, m);
    CHECK(at(s, light_layer(s, 0, quality_fast()), x, y) > 0.1f);  // shows no shadows, still lit
  }
  ShadowMode parsed{};
  CHECK(parse_shadow_mode("none", parsed));
  CHECK(parsed == ShadowMode::None);
  CHECK_FALSE(parse_shadow_mode("maybe", parsed));
}

TEST_CASE("light2p_lighting_off_and_unlit_layers") {
  LayerStack s = frame();
  const int scr = screen(s, 3.0f);
  s.lights.push_back(point(0, 0, 0));
  Stats st;
  s.lighting = false;  // the scene switch: nothing is computed, colors as painted
  const auto img = render(s, quality_fast(), &st);
  CHECK(st.rays == 0);
  CHECK(st.pixels == 0);
  CHECK(img[0] == 255);

  s.lighting = true;
  s.layers[static_cast<std::size_t>(scr)].lit = false;  // per layer
  Stats st2;
  CHECK(render(s, quality_fast(), &st2)[0] == 255);
  CHECK(st2.pixels == 0);
}

TEST_CASE("light2p_glass_tints_and_shadow_properties") {
  LayerStack s = frame();
  const int scr = screen(s, 3.0f);
  const int glass = s.add_layer("Glass", 1.0f, 0.0f);
  fill_rect(s, glass, -4, -4, 4, 4, {1, 0, 0}, {1.0f, 0.25f, 0.0f}, 0.3f);  // stained glass: red passes
  s.lights.push_back(point(0, 0, 0));
  auto irr = light_layer(s, scr, quality_fast());
  const float r = at(s, irr, 0.05f, 0.05f, 0), g = at(s, irr, 0.05f, 0.05f, 1), b = at(s, irr, 0.05f, 0.05f, 2);
  CHECK(r > 0.0f);
  CHECK(g == doctest::Approx(r * 0.25f).epsilon(0.001));
  CHECK(b == 0.0f);

  // shadow_opacity 0.5: half of the blocked light comes through. shadow_tint colors what is blocked.
  s.layers[static_cast<std::size_t>(glass)].shadow_opacity = 0.5f;
  irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 0.05f, 0.05f, 2) == doctest::Approx(r * 0.5f).epsilon(0.001));
  s.layers[static_cast<std::size_t>(glass)].shadow_opacity = 1.0f;
  s.layers[static_cast<std::size_t>(glass)].shadow_tint = {0.0f, 0.0f, 0.2f};
  irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 0.05f, 0.05f, 2) == doctest::Approx(r * 0.2f).epsilon(0.001));
}

TEST_CASE("light2p_layer_links_proxy_casts_onto_and_light_layers") {
  LayerStack s = frame();
  const int scr = screen(s, 3.0f, "Ground");
  s.layers[static_cast<std::size_t>(scr)].shadows = ShadowMode::Receive;  // does not hide the sky behind it
  const int sky = screen(s, 4.0f, "Sky");
  const int leaves = s.add_layer("Leaves", 1.0f, 0.0f);  // detailed: covers the left half
  fill_rect(s, leaves, -4, -4, 0, 4, {0, 1, 0});
  const int blob = s.add_layer("LeavesShadow", 1.0f, 0.0f);  // simple stand-in: covers the right half instead
  fill_rect(s, blob, 0, -4, 4, 4, {0, 0, 0}, {}, 0.0f);      // invisible, but solid for light
  s.lights.push_back(point(0, 0, 0));
  REQUIRE(s.validate() == "");
  CHECK(at(s, light_layer(s, scr, quality_fast()), -2.05f, 0.05f) == 0.0f);  // both cast: all dark
  CHECK(at(s, light_layer(s, scr, quality_fast()), 2.05f, 0.05f) == 0.0f);

  s.layers[static_cast<std::size_t>(leaves)].proxy = blob;  // "that layer casts for me"
  auto irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, -2.05f, 0.05f) > 0.1f);   // the leaves themselves no longer cast
  CHECK(at(s, irr, 2.05f, 0.05f) == 0.0f);   // the stand-in does
  CHECK(at(s, light_layer(s, leaves, quality_fast()), -1.05f, 0.05f) > 0.1f);  // and does not shade its owner

  s.layers[static_cast<std::size_t>(blob)].casts_onto = {scr};  // only onto the ground, not the sky
  CHECK(at(s, light_layer(s, sky, quality_fast()), 3.05f, 0.05f) > 0.0f);
  CHECK(at(s, light_layer(s, scr, quality_fast()), 2.05f, 0.05f) == 0.0f);

  s.lights[0].layers = {sky};  // a light that only affects the sky
  CHECK(at(s, light_layer(s, scr, quality_fast()), -2.05f, 0.05f) == 0.0f);
  CHECK(at(s, light_layer(s, sky, quality_fast()), -3.05f, 0.05f) > 0.0f);

  // Bad links are reported, not rendered.
  s.layers[static_cast<std::size_t>(blob)].proxy = leaves;
  CHECK(s.validate().find("cycle") != std::string::npos);
  s.layers[static_cast<std::size_t>(blob)].proxy = -1;
  s.layers[static_cast<std::size_t>(blob)].casts_onto = {99};
  CHECK(s.validate().find("does not exist") != std::string::npos);
}

TEST_CASE("light2p_light_inside_a_layer_is_stopped_by_its_walls") {
  // The lamp is in the plane of the cut walls: the wall to its right stops the light in
  // that plane, the window lets a beam out; the wall's own surface is lit, its inside is not.
  LayerStack s = frame();
  const int walls = s.add_layer("Walls", 0.0f, 1.0f);
  fill_rect(s, walls, -4, -4, 4, -3, {1, 1, 1});       // floor
  fill_rect(s, walls, 1.0f, -3, 2.0f, 4, {1, 1, 1});   // a wall 1 m thick at x 1..2
  cut_rect(s, walls, 1.0f, -1.0f, 2.0f, 0.0f);         // window at y -1..0
  fill_rect(s, walls, 3.0f, -3, 3.2f, 4, {1, 1, 1});   // a post outside, at x 3..3.2
  s.layers[static_cast<std::size_t>(walls)].skin = 0.25f;
  s.lights.push_back(point(-1.0f, -0.5f, 0.0f));  // in the room, at window height
  REQUIRE(s.validate() == "");
  const auto irr = light_layer(s, walls, quality_fast());
  CHECK(at(s, irr, 1.05f, 2.05f) > 0.0f);     // the wall's room-side surface (inside the skin) is lit
  CHECK(at(s, irr, 1.75f, 2.05f) == 0.0f);    // deep inside the wall: dark
  CHECK(at(s, irr, 3.05f, -0.45f) > 0.0f);    // the post, seen through the window: lit
  CHECK(at(s, irr, 3.05f, 2.55f) == 0.0f);    // the post above the window line: in the wall's shadow
  CHECK(at(s, irr, -2.05f, -3.05f) > 0.0f);   // the floor in the room
}

TEST_CASE("light2p_directional_and_spot") {
  LayerStack s = frame();
  const int scr = screen(s, 3.0f);
  const int wall = s.add_layer("Wall", 1.0f, 0.0f);
  fill_rect(s, wall, -1, -1, 1, 1, {0.5f, 0.5f, 0.5f});
  Light sun;
  sun.kind = LightKind::Directional;
  sun.dx = 1.0f;  // travels right and into the scene at 45 degrees: the shadow shifts by the layer gap (2 m)
  sun.dy = 0.0f;
  sun.dz = 1.0f;
  sun.power = 2.0f;
  sun.radius = 0.0f;
  s.lights.push_back(sun);
  REQUIRE(s.validate() == "");
  s.layers[static_cast<std::size_t>(scr)].facing = 0.0f;
  auto irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 2.05f, 0.05f) == 0.0f);  // shadow of x -1..1 lands on x 1..3
  CHECK(at(s, irr, 0.05f, 0.05f) == doctest::Approx(2.0f));
  CHECK(at(s, irr, 3.55f, 0.05f) == doctest::Approx(2.0f));

  s.lights.clear();
  Light spot = point(0, 0, 0);
  spot.kind = LightKind::Spot;
  spot.dx = 0;
  spot.dy = 0;
  spot.dz = 1;  // straight into the scene
  spot.cone = 0.3f;
  spot.cone_soft = 0.05f;
  spot.casts_shadows = false;
  s.lights.push_back(spot);
  irr = light_layer(s, scr, quality_fast());
  CHECK(at(s, irr, 0.05f, 0.05f) > 0.5f);   // on the axis
  CHECK(at(s, irr, 2.05f, 0.05f) == 0.0f);  // 34 degrees off: outside the cone
}

TEST_CASE("light2p_soft_shadows_and_softness_property") {
  LayerStack s = frame();
  const int scr = screen(s, 3.0f);
  const int wall = s.add_layer("Wall", 1.0f, 0.0f);
  fill_rect(s, wall, -4, -4, 0, 4, {0.5f, 0.5f, 0.5f});
  Light g = point(0, 0, 0);
  g.radius = 0.4f;
  s.lights.push_back(g);
  Quality q = quality_offline();
  const auto soft = light_layer(s, scr, q);
  const float edge = at(s, soft, 0.05f, 2.05f), lit = at(s, soft, 3.05f, 2.05f), dark = at(s, soft, -3.05f, 2.05f);
  CHECK(dark == 0.0f);
  CHECK(edge > 0.0f);
  CHECK(edge < lit);  // penumbra: partly lit
  s.layers[static_cast<std::size_t>(scr)].shadow_softness = 0.0f;  // the layer asks for hard shadows
  const auto hard = light_layer(s, scr, q);
  CHECK(at(s, hard, -0.45f, 2.05f) == 0.0f);
}

TEST_CASE("light2p_result_does_not_depend_on_threads") {
  LayerStack s = demo_building(2);
  REQUIRE(s.validate() == "");
  Quality q = quality_default();
  q.threads = 1;
  const std::uint64_t one = hash_bytes(render(s, q));
  q.threads = 4;
  CHECK(hash_bytes(render(s, q)) == one);
  q.threads = 3;
  CHECK(hash_bytes(render(s, q)) == one);
}

TEST_CASE("light2p_degenerate_input_gives_no_nan") {
  LayerStack s = frame();
  const int scr = screen(s, 0.0f);
  const int wall = s.add_layer("Wall", 0.0f, 0.0f);  // same depth as the screen, zero thickness
  fill_rect(s, wall, -1, -1, 1, 1, {0.5f, 0.5f, 0.5f});
  s.lights.push_back(point(0.05f, 0.05f, 0.0f));   // exactly on a pixel center, in the plane
  s.lights.push_back(point(1.0f, 1.0f, 0.0f));     // exactly on the corner of the wall
  Light zero = point(0, 0, 1);
  zero.power = 0.0f;
  s.lights.push_back(zero);
  REQUIRE(s.validate() == "");
  for (int layer : {scr, wall})
    for (float v : light_layer(s, layer, quality_default())) {
      CHECK(v == v);  // not NaN
      CHECK(v >= 0.0f);
      CHECK(v < 1e9f);
    }
  s.lights[0].x = std::numeric_limits<float>::quiet_NaN();
  CHECK(s.validate().find("finite") != std::string::npos);
  s.lights[0].x = 0.0f;
  s.layers[static_cast<std::size_t>(scr)].transmit.pop_back();
  CHECK(s.validate().find("raster size") != std::string::npos);
}

TEST_CASE("light2p_building_reference_scene") {
  // The owner's example: lamp in the room, three layers, a window in the cut wall.
  LayerStack s = demo_building(4);  // 640 x 360, 0.025 m per pixel
  REQUIRE(s.validate() == "");
  int back = -1, walls = -1, backdrop = -1;
  for (std::size_t i = 0; i < s.layers.size(); ++i) {
    if (s.layers[i].name == "BackWall") back = static_cast<int>(i);
    if (s.layers[i].name == "Walls") walls = static_cast<int>(i);
    if (s.layers[i].name == "Backdrop") backdrop = static_cast<int>(i);
  }
  REQUIRE(back >= 0);
  REQUIRE(walls >= 0);
  REQUIRE(backdrop >= 0);
  s.lights.resize(1);  // the lamp only
  const Quality q = quality_fast();
  const auto on_back = light_layer(s, back, q);
  const auto on_walls = light_layer(s, walls, q);
  const auto on_backdrop = light_layer(s, backdrop, q);
  CHECK(at(s, on_back, 0.6f, 2.0f) > 0.5f);        // the room's back wall is lit
  CHECK(at(s, on_walls, 5.7f, 2.0f) > 0.0f);       // the tree outside, at window height: lit through the window
  // ...through bluish glass: the warm lamp (1, 0.82, 0.55) times the pane (0.70, 0.86, 1.0).
  CHECK(at(s, on_walls, 5.7f, 2.0f, 2) / at(s, on_walls, 5.7f, 2.0f, 0) == doctest::Approx(0.55 / 0.70).epsilon(0.02));
  CHECK(at(s, on_walls, 5.7f, 3.5f) == 0.0f);      // the crown, above the line lamp -> window top: the wall shades it
  CHECK(at(s, on_walls, -6.0f, -0.5f) == 0.0f);    // ground left of the building: the left wall has no window
  CHECK(at(s, on_backdrop, -6.0f, 6.0f) == 0.0f);  // the backdrop behind the building: the back wall hides the lamp

  // The picture can be written out.
  const auto img = render(demo_building(1), quality_fast());
  const std::string path = (std::filesystem::temp_directory_path() / "kinex_light2p_test.png").string();
  std::string err;
  CHECK_MESSAGE(write_png(path, img, 160, 90, err), err);
  CHECK(std::filesystem::file_size(path) > 160u * 90u * 4u);
  std::filesystem::remove(path);
}
