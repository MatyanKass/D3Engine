// The d3sound backend: what a level does to its sounds. Everything is measured on the
// rendered PCM or in the library's own numbers; no AudioZone unless the test is about it.
#include <doctest/doctest.h>

#ifdef KINEX_HAS_D3SOUND

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "audio/acoustic_geometry.h"
#include "audio/backends.h"
#include "audio/builtin_backends.h"
#include "audio/clip.h"
#include "audio/d3sound_audio.h"
#include "cells/cell_sim.h"
#include "scene/scene.h"

using namespace d3;
using namespace d3::audio;

namespace {

constexpr int kHz = 48000;

struct Level {
  Scene scene;
  std::unique_ptr<IAudioRuntime> audio;
  EntityId ears;
  const ICellSim* cells = nullptr;

  Level() {
    register_builtin_audio_backends();
    std::string error;
    audio = make_audio("d3sound", 32, error);
    REQUIRE(audio);
    Pcm noise;
    noise.rate = kHz;
    noise.channels = 1;
    std::mt19937 g(7);
    for (int i = 0; i < kHz; ++i) noise.samples.push_back(float(g() % 20001) / 20000 - 0.5f);
    audio->add_clip("noise", noise);
    Pcm click;
    click.rate = kHz;
    click.channels = 1;
    click.samples.assign(480, 0.0f);
    for (int i = 0; i < 240; ++i) click.samples[std::size_t(i)] = float(g() % 20001) / 20000 - 0.5f;
    audio->add_clip("click", click);
    ears = scene.create("Ears");
    scene.find(ears)->transform = Transform2D{};
    scene.find(ears)->audio_listener = AudioListener{};
  }
  void listen_at(vec2 p) { scene.find(ears)->transform->pos = p; }
  EntityId box(vec2 pos, vec2 half, float rot = 0, EntityId parent = kNoEntity) {
    const EntityId id = scene.create("Box", parent);
    Entity& e = *scene.find(id);
    e.transform = Transform2D{};
    e.transform->pos = pos;
    e.transform->rot = rot;
    e.collider = Collider2D{};
    e.collider->half = half;
    return id;
  }
  // A closed w x h room with 0.5 m walls, floor at y = 0.
  void room(vec2 c, float w, float h) {
    box({c.x, c.y - 0.25f}, {w / 2 + 0.5f, 0.25f});
    box({c.x, c.y + h + 0.25f}, {w / 2 + 0.5f, 0.25f});
    box({c.x - w / 2 - 0.25f, c.y + h / 2}, {0.25f, h / 2});
    box({c.x + w / 2 + 0.25f, c.y + h / 2}, {0.25f, h / 2});
  }
  std::uint32_t play(const std::string& clip, vec2 pos, bool loop = true, EntityId entity = kNoEntity) {
    AudioPlay p;
    p.clip = clip;
    p.loop = loop;
    p.spatial = p.has_pos = true;
    p.pos = pos;
    p.max_distance = 1000;
    p.entity = entity;
    std::uint32_t v = 0;
    std::string code, error;
    REQUIRE(audio->play(p, v, code, error));
    return v;
  }
  std::vector<float> run(double seconds) {
    std::vector<float> out;
    std::vector<float> b(1600);
    for (int i = 0; i < int(std::lround(seconds * 60)); ++i) {
      audio->update(AudioFrame{scene, 1.0 / 60, cells});
      audio->render(b.data(), 800);
      out.insert(out.end(), b.begin(), b.end());
    }
    return out;
  }
  float muffled(std::uint32_t voice) {
    float db = -1;
    REQUIRE(d3sound_occlusion(*audio, voice, db));
    return db;
  }
  D3SoundStats stats() const {
    D3SoundStats s;
    d3sound_stats(*audio, s);
    return s;
  }
};

double rms(const std::vector<float>& x, double from, double to) {
  double e = 0;
  const std::size_t a = std::size_t(from * kHz) * 2, b = std::min(x.size(), std::size_t(to * kHz) * 2);
  for (std::size_t i = a; i < b; ++i) e += double(x[i]) * x[i];
  return std::sqrt(e / double(std::max<std::size_t>(1, b - a)));
}
double db(double r) { return 20 * std::log10(std::max(r, 1e-9)); }

// Share of the highs: the first difference is a high-pass filter.
double brightness(const std::vector<float>& x, double from) {
  double hi = 0, all = 0;
  for (std::size_t i = std::size_t(from * kHz) * 2 + 2; i < x.size(); ++i) {
    const double d = x[i] - x[i - 2];
    hi += d * d;
    all += double(x[i]) * x[i];
  }
  return hi / std::max(all, 1e-20);
}

// Loudness (dB against the direct sound) of what is left 0.25-0.6 s after a click.
double echo(Level& l, vec2 source) {
  l.run(1.0);
  l.play("click", source, true);  // looping 10 ms: a steady sound first, so the room is measured
  l.run(1.0);
  const auto steady = l.run(0.3);
  l.audio->stop_all(0);
  const auto tail = l.run(0.7);
  return db(rms(tail, 0.25, 0.6) / rms(steady, 0, 0.3));
}

// A cell world that is only a picture of materials.
class PictureCells final : public ICellSim {
 public:
  int w, h;
  std::vector<std::uint8_t> field;
  CellWorld2D s;
  std::vector<std::uint8_t> none;
  PictureCells(int w_, int h_) : w(w_), h(h_), field(std::size_t(w_) * std::size_t(h_), 0) {}
  void set(int x0, int y0, int x1, int y1, int m) {
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) field[std::size_t(y) * std::size_t(w) + std::size_t(x)] = std::uint8_t(m);
  }
  EntityId entity() const override { return 1; }
  int width() const override { return w; }
  int height() const override { return h; }
  vec2 at{};
  float cell_size() const override { return 0.05f; }
  vec2 origin() const override { return at; }
  void set_origin(vec2 p) override { at = p; }
  void apply_settings(const CellWorld2D&) override {}
  const CellWorld2D& settings() const override { return s; }
  std::vector<CellMaterialInfo> materials() const override {
    return {{"air", "gas", 0}, {"stone", "solid", 0}, {"sand", "powder", 0}, {"water", "liquid", 0}};
  }
  int find_material(const std::string&) const override { return -1; }
  int paint(int, int, int, int) override { return 0; }
  int fill(int, int, int, int, int) override { return 0; }
  CellProbe probe(int, int) const override { return {}; }
  int set_temperature(int, int, int, int, float) override { return 0; }
  CellStats stats() const override { return {}; }
  std::uint64_t hash() const override { return 0; }
  int set_pressure(int, int, int, int, float) override { return 0; }
  int set_humidity(int, int, int, int, float) override { return 0; }
  int paint_stroke(int, int, int, int, int, int) override { return 0; }
  bool set_direction(int, int, int) override { return false; }
  bool set_slowness(int, int, int) override { return false; }
  void set_control(int, float) override {}
  float control(int) const override { return 0; }
  double energy_made() const override { return 0; }
  double power() const override { return 0; }
  std::vector<CellPresetInfo> presets() const override { return {}; }
  bool build_preset(const std::string&, IPhysics2D*, std::string&) override { return false; }
  void set_performance(int, int) override {}
  int optimization() const override { return 0; }
  void detach_bodies(IPhysics2D*) override {}
  void set_focus(int, int, int, int) override {}
  std::size_t take_events(std::vector<CellStateEvent>&) override { return 0; }
  void tick(int) override {}
  void step(IPhysics2D*) override {}
  const std::uint8_t* material_field() const override { return field.data(); }
  const std::vector<std::uint8_t>& rgba() override { return none; }
  CellRect take_image_dirty(const void*) override { return {}; }
  void forget_consumer(const void*) override {}
};

}  // namespace

TEST_CASE("audio_d3sound_a_wall_makes_sound_quieter_and_duller") {
  std::vector<float> heard[2];
  float loss[2];
  for (const int wall : {0, 1}) {
    Level l;
    l.box({0, -1.5f}, {40, 0.5f});
    if (wall) l.box({3, 9}, {0.2f, 10});  // 20 m high
    const std::uint32_t v = l.play("noise", {6, 0});
    l.run(1.0);
    heard[wall] = l.run(0.5);
    loss[wall] = l.muffled(v);
  }
  CHECK(loss[0] == doctest::Approx(0).epsilon(0.1));
  CHECK(loss[1] > 15);
  CHECK(db(rms(heard[1], 0, 0.5) / rms(heard[0], 0, 0.5)) < -10);
  CHECK(brightness(heard[1], 0) < 0.5 * brightness(heard[0], 0));
}

TEST_CASE("audio_d3sound_walls_of_many_pieces_do_not_leak") {
  // The wall stands on the floor and reaches the ceiling, built from stacked boxes.
  for (const int pieces : {1, 2, 5}) {
    CAPTURE(pieces);
    Level l;
    l.room({0, 0}, 16, 5);
    for (int i = 0; i < pieces; ++i) l.box({0, 5 * (i + 0.5f) / pieces}, {0.15f, 2.5f / pieces});
    std::mt19937 g(3);
    const auto u = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(g); };
    float worst = 1e9f;
    l.run(0.1);
    for (int i = 0; i < 40; ++i) {
      l.listen_at({u(-7, -1), u(0.2f, 4.8f)});
      const std::uint32_t v = l.play("noise", {u(1, 7), u(0.2f, 4.8f)});
      l.run(1.0 / 60);
      worst = std::min(worst, l.muffled(v));
      l.audio->stop_all(0);
      l.run(2.0 / 60);
    }
    CHECK(worst > 30);
  }
}

TEST_CASE("audio_d3sound_a_doorway_lets_sound_through") {
  float loss[2];
  for (const int door : {0, 1}) {
    Level l;
    l.room({0, 0}, 16, 5);
    if (door) l.box({0, 3.5f}, {0.15f, 1.5f});  // 2 m free below
    else l.box({0, 2.5f}, {0.15f, 2.5f});
    l.listen_at({-4, 3.5f});
    const std::uint32_t v = l.play("noise", {4, 3.5f});
    l.run(0.2);
    loss[door] = l.muffled(v);
  }
  CHECK(loss[1] > 5);              // around the corner: quieter
  CHECK(loss[1] < loss[0] - 10);   // but not like through the wall
}

TEST_CASE("audio_d3sound_places_echo_by_their_shape") {
  double field, small, cave;
  {
    Level l;
    l.box({0, -1}, {60, 0.5f});
    field = echo(l, {4, 0.5f});
  }
  {
    Level l;
    l.room({0, -1}, 6, 3);
    small = echo(l, {2, 0.5f});
  }
  {
    Level l;
    l.room({0, -1}, 30, 12);
    cave = echo(l, {4, 0.5f});
  }
  MESSAGE("tail after 0.25 s: open field " << field << " dB, room 6x3 " << small << " dB, cave 30x12 " << cave << " dB");
  CHECK(field < -45);
  CHECK(small > field + 12);
  CHECK(cave > small + 3);
}

TEST_CASE("audio_d3sound_one_level_with_a_cave_and_the_open_air") {
  Level l;  // ground everywhere, a cave under a rock on the right
  l.box({0, -1.5f}, {60, 0.5f});
  l.box({35, 9}, {15, 1});
  l.box({50.5f, 4}, {0.5f, 6});
  l.box({19.5f, 6}, {0.5f, 3});  // a 4 m high entrance
  l.listen_at({-20, 0});
  const double outside = echo(l, {-16, 0});
  l.listen_at({35, 0});
  const double inside = echo(l, {39, 0});
  MESSAGE("tail after 0.25 s: outside " << outside << " dB, in the cave " << inside << " dB");
  CHECK(inside > outside + 15);
  CHECK(l.stats().rebuilds == 1);  // the same geometry served both
}

TEST_CASE("audio_d3sound_zones_and_set_reverb_override_the_shape") {
  double by_shape, outdoor, wet0, cave;
  for (int i = 0; i < 4; ++i) {
    Level l;
    l.room({0, -1}, 12, 6);
    if (i == 1 || i == 3) {
      const EntityId z = l.scene.create("Zone");
      l.scene.find(z)->transform = Transform2D{};
      l.scene.find(z)->audio_zone = AudioZone{i == 1 ? ReverbPreset::Outdoor : ReverbPreset::Cave, {30, 30}, 1};
    }
    if (i == 2) CHECK(l.audio->set_reverb("none", 0));
    (i == 0 ? by_shape : i == 1 ? outdoor : i == 2 ? wet0 : cave) = echo(l, {3, 0.5f});
  }
  CHECK(outdoor < by_shape - 4);  // the walls still stand
  CHECK(cave > by_shape + 1);
  CHECK(wet0 < -80);
}

TEST_CASE("audio_d3sound_own_body_does_not_muffle") {
  Level l;
  l.box({0, -1.5f}, {40, 0.5f});
  const EntityId crate = l.box({5, 0}, {0.5f, 0.5f});  // moving
  l.scene.find(crate)->body = RigidBody2D{};
  const EntityId horn = l.scene.create("Horn", crate);  // a child without a collider
  l.scene.find(horn)->transform = Transform2D{};
  l.scene.find(horn)->transform->pos = {0.4f, 0};  // on the far side of the crate
  const EntityId speaker = l.box({-5, 0}, {0.5f, 1});  // static, the sound is in its middle
  l.run(0.1);
  const std::uint32_t a = l.play("noise", {5, 0}, true, crate);
  const std::uint32_t b = l.play("noise", {5.4f, 0}, true, horn);
  const std::uint32_t c = l.play("noise", {-5, 0}, true, speaker);
  const std::uint32_t behind = l.play("noise", {7, 0});  // somebody else's sound is muffled
  l.run(0.3);
  CHECK(l.muffled(a) < 0.5f);
  CHECK(l.muffled(b) < 0.5f);
  CHECK(l.muffled(c) < 0.5f);
  CHECK(l.muffled(behind) > 3);
  CHECK(l.stats().moving == 1);
}

TEST_CASE("audio_d3sound_the_listeners_own_body_and_a_camera_in_the_ground") {
  Level l;
  l.box({0, -3}, {40, 2});
  l.scene.find(l.ears)->collider = Collider2D{};
  l.scene.find(l.ears)->collider->half = {0.4f, 0.9f};
  l.scene.find(l.ears)->body = RigidBody2D{};
  const std::uint32_t v = l.play("noise", {5, 0});
  l.run(0.2);
  CHECK(l.muffled(v) < 0.5f);
  l.scene.find(l.ears)->collider.reset();
  l.listen_at({0, -1.8f});  // 0.8 m under the surface
  l.run(0.3);
  CHECK(l.muffled(v) < 8);
}

TEST_CASE("audio_d3sound_moving_things_do_not_rebuild_the_level") {
  Level l;
  l.room({0, 0}, 20, 8);
  const EntityId crate = l.box({0, 1}, {0.5f, 0.5f});
  l.scene.find(crate)->body = RigidBody2D{};
  const EntityId lift = l.box({5, 1}, {1.5f, 0.2f});  // no body: a script moves it
  l.listen_at({-5, 1});
  l.play("noise", {4, 4});
  l.run(1.0);
  CHECK(l.stats().rebuilds == 1);
  CHECK(l.stats().still == 5);
  const int fields = l.stats().simulations;
  for (int i = 0; i < 180; ++i) {
    l.scene.find(crate)->transform->pos.x = -3 + float(i) * 0.03f;
    l.scene.find(lift)->transform->pos.y = 1 + float(i) * 0.02f;
    l.run(1.0 / 60);
  }
  CHECK(l.stats().rebuilds == 2);  // once: the lift became a moving thing
  CHECK(l.stats().still == 4);
  CHECK(l.stats().moving == 2);
  CHECK(l.stats().simulations - fields <= 7);
}

TEST_CASE("audio_d3sound_a_level_that_changes") {
  Level l;
  l.room({0, 0}, 16, 5);
  const EntityId door = l.box({0, 2.5f}, {0.15f, 2.5f});
  l.listen_at({-3, 2});
  const std::uint32_t v = l.play("noise", {3, 2});
  l.run(0.5);
  CHECK(l.muffled(v) > 25);
  l.scene.find(door)->collider->sensor = true;  // opened
  l.run(0.5);
  CHECK(l.muffled(v) < 0.5f);
  l.scene.find(door)->collider->sensor = false;
  l.run(0.5);
  CHECK(l.muffled(v) > 25);
  const float concrete = l.muffled(v);
  l.scene.find(door)->sound_material = SoundMaterial{SoundSurface::Curtain};
  l.run(0.5);
  CHECK(l.muffled(v) < concrete - 5);
  l.scene.clear();
  l.run(0.5);
  CHECK(l.stats().still == 0);
}

TEST_CASE("audio_d3sound_rotated_round_and_small_shapes") {
  Level l;
  l.box({0, 0}, {0.2f, 30}, 0.5f);
  l.listen_at({-4, 0});
  std::uint32_t v = l.play("noise", {4, 0});
  l.run(0.2);
  CHECK(l.muffled(v) > 20);
  Level r;
  const EntityId ball = r.box({3, 0}, {1, 1});
  r.scene.find(ball)->collider->shape = ColliderShape::Circle;
  r.scene.find(ball)->collider->radius = 1.5f;
  v = r.play("noise", {6, 0});
  r.run(0.2);
  const float still = r.muffled(v);
  CHECK(still > 3);
  r.scene.find(ball)->body = RigidBody2D{};  // the same ball, now rolling
  r.run(0.5);
  CHECK(r.stats().moving == 1);
  CHECK(r.muffled(v) == doctest::Approx(still).epsilon(0.35));
  const EntityId pebble = r.box({1, 0}, {0.05f, 0.05f});
  r.scene.find(pebble)->body = RigidBody2D{};
  r.run(0.1);
  CHECK(r.stats().moving == 1);
}

TEST_CASE("audio_d3sound_two_d_plus_walls_are_sprites") {
  Level l;
  LayerDef back, walls;
  back.z = 2;
  back.thickness = 0.1f;
  walls.z = 1;
  walls.thickness = 1;
  l.scene.layers.defs[1] = back;
  l.scene.layers.defs[2] = walls;
  const auto sprite = [&](vec2 pos, vec2 size, int layer) {
    const EntityId id = l.scene.create("Sprite");
    l.scene.find(id)->transform = Transform2D{};
    l.scene.find(id)->transform->pos = pos;
    l.scene.find(id)->transform->layer = layer;
    l.scene.find(id)->sprite = Sprite{};
    l.scene.find(id)->sprite->size = size;
  };
  sprite({0, 2}, {6, 4}, 1);      // the back wall of the room: scenery, not an obstacle
  sprite({3, 2}, {0.4f, 30}, 2);  // a wall
  l.listen_at({0, 2});
  const std::uint32_t in = l.play("noise", {-2, 2}), out = l.play("noise", {5, 2});
  l.run(0.2);
  CHECK(l.stats().still == 1);
  CHECK(l.muffled(in) < 0.5f);
  CHECK(l.muffled(out) > 20);
}

TEST_CASE("audio_d3sound_cells_are_walls") {
  Level l;
  PictureCells cells(256, 144);  // 12.8 x 7.2 m
  cells.set(0, 0, 256, 20, 1);
  cells.set(120, 20, 130, 144, 1);
  cells.set(130, 20, 256, 60, 3);  // water is no wall
  l.cells = &cells;
  l.listen_at({3, 2});
  const std::uint32_t v = l.play("noise", {10, 2});
  l.run(0.2);
  CHECK(l.stats().still == 2);
  CHECK(l.muffled(v) > 25);
  cells.set(120, 20, 130, 80, 0);  // dug through
  l.run(1.5);
  CHECK(l.muffled(v) < 0.5f);
  const int rebuilds = l.stats().rebuilds;
  std::mt19937 g(1);
  for (int i = 0; i < 40; ++i) {  // a trickle of sand: a few blocks change all the time
    const int x = int(g() % 240), y = 20 + int(g() % 100);
    cells.set(x, y, x + 6, y + 6, 2);
    l.run(0.1);
  }
  CHECK(l.stats().rebuilds - rebuilds <= 3);
}

TEST_CASE("audio_d3sound_sounds_that_sank_into_the_ground") {
  Level l;  // steps and hits are a few millimetres deep more often than not
  l.box({0, -1}, {40, 1});
  l.listen_at({0, 1});
  for (const float y : {0.02f, 0.0f, -0.003f, -0.02f, -0.2f}) {
    CAPTURE(y);
    const std::uint32_t v = l.play("noise", {4, y});
    l.run(0.1);
    CHECK(l.muffled(v) < 0.5f);
    l.audio->stop_all(0);
  }
  const std::uint32_t deep = l.play("noise", {4, -1});  // a sound inside the rock stays there
  l.run(0.1);
  CHECK(l.muffled(deep) > 20);
}

TEST_CASE("audio_d3sound_ground_of_tiles_is_like_one_box") {
  Level l;
  for (int x = -30; x < 30; ++x)
    for (int y = 0; y < 6; ++y) l.box({float(x) + 0.5f, -float(y) - 0.5f}, {0.5f, 0.5f});
  const std::uint32_t v = l.play("noise", {5, 1});
  for (const float depth : {0.1f, 0.4f, 0.8f, 1.5f, 2.5f}) {
    CAPTURE(depth);
    l.listen_at({0.3f, -depth});
    l.run(0.3);
    CHECK(l.muffled(v) < 0.5f);
  }
  CHECK(l.stats().still == 360);
}

TEST_CASE("audio_d3sound_a_part_of_a_machine_is_not_muffled_by_it") {
  Level l;
  const EntityId machine = l.box({5, 1}, {1, 2});
  const EntityId speaker = l.scene.create("Speaker", machine);
  l.scene.find(speaker)->transform = Transform2D{};
  l.run(0.1);
  const std::uint32_t own = l.play("noise", {5, 1}, true, speaker), other = l.play("noise", {5, 1});
  l.run(0.2);
  CHECK(l.muffled(own) < 0.5f);
  CHECK(l.muffled(other) > 20);
}

TEST_CASE("audio_d3sound_scripts_move_scale_and_spawn_without_rebuilds") {
  Level l;
  l.room({0, 0}, 16, 5);
  const EntityId door = l.box({0, 2.5f}, {0.15f, 2.5f});
  const EntityId zone = l.scene.create("Zone");
  l.scene.find(zone)->transform = Transform2D{};
  l.scene.find(zone)->audio_zone = AudioZone{ReverbPreset::SmallRoom, {2, 2}, 1};
  l.play("noise", {3, 2});
  l.run(1.0);
  const int rebuilds = l.stats().rebuilds;
  std::vector<EntityId> shots;
  for (int i = 0; i < 300; ++i) {
    l.scene.find(door)->transform->scale.y = 0.5f + 0.4f * std::sin(float(i) * 0.05f);
    l.scene.find(zone)->transform->pos.x = float(i) * 0.01f;
    if (i % 12 == 0) shots.push_back(l.box({-7, 2}, {0.2f, 0.2f}));
    for (const EntityId s : shots) l.scene.find(s)->transform->pos.x += 0.3f;
    if (shots.size() > 3) {
      l.scene.destroy(shots.front());
      shots.erase(shots.begin());
    }
    l.run(1.0 / 60);
  }
  CHECK(l.stats().rebuilds - rebuilds <= 1);  // the door became a moving thing
}

TEST_CASE("audio_d3sound_a_level_moved_once_stays_a_level") {
  Level l;
  const EntityId root = l.scene.create("Root");
  l.scene.find(root)->transform = Transform2D{};
  l.box({0, -0.25f}, {15, 0.25f}, 0, root);
  l.box({0, 10.25f}, {15, 0.25f}, 0, root);
  l.box({-15, 5}, {0.25f, 5}, 0, root);
  l.box({15, 5}, {0.25f, 5}, 0, root);
  l.box({3, 5}, {0.2f, 5}, 0, root);
  l.listen_at({-2, 2});
  std::uint32_t v = l.play("noise", {7, 2});
  l.run(0.5);
  const float wall = l.muffled(v);
  l.audio->stop_all(0);
  const double before = echo(l, {-4, 2});
  l.scene.find(root)->transform->pos.x = 0.02f;
  v = l.play("noise", {7, 2});
  l.run(1.0);
  CHECK(l.stats().moving == 5);
  CHECK(l.muffled(v) == doctest::Approx(wall).epsilon(0.05));
  l.audio->stop_all(0);
  CHECK(std::fabs(echo(l, {-4, 2}) - before) < 3);
  l.run(2.0);
  CHECK(l.stats().still == 5);  // at rest again
  CHECK(l.stats().moving == 0);
}

TEST_CASE("audio_d3sound_thin_cell_walls_and_a_world_that_moves") {
  for (const int thick : {2, 3, 4})
    for (int at = 120; at < 125; ++at) {
      CAPTURE(thick);
      CAPTURE(at);
      Level l;
      PictureCells cells(256, 144);
      cells.set(at, 0, at + thick, 144, 1);
      l.cells = &cells;
      l.listen_at({3, 3});
      const std::uint32_t v = l.play("noise", {10, 3});
      l.run(0.1);
      CHECK(l.muffled(v) > 15);
      if (thick != 4 || at != 120) continue;
      cells.set_origin({20, 0});
      l.run(3.0);
      CHECK(l.muffled(v) < 0.5f);
      l.listen_at({23, 3});
      const std::uint32_t w = l.play("noise", {30, 3});
      l.run(0.1);
      CHECK(l.muffled(w) > 15);
    }
  Level l;  // a thin layer on thick ground is not a wall of its own: feet stay above it
  PictureCells cells(256, 144);
  cells.set(0, 0, 256, 41, 1);
  l.cells = &cells;
  l.listen_at({3, 3});
  const std::uint32_t v = l.play("noise", {8, 2.06f});
  l.run(0.1);
  CHECK(l.muffled(v) < 0.5f);
}

TEST_CASE("audio_d3sound_an_empty_clip_has_ended") {
  Level l;
  Pcm nothing;
  nothing.rate = kHz;
  nothing.channels = 1;
  l.audio->add_clip("nothing", nothing);
  const std::uint32_t v = l.play("nothing", {1, 0}, false);
  CHECK(v != 0);
  l.run(0.1);
  const auto ended = l.audio->take_ended();
  REQUIRE(ended.size() == 1);
  CHECK(ended[0].voice == v);
  CHECK(ended[0].reason == "ended");
}

TEST_CASE("audio_d3sound_headless_does_no_acoustics") {
  Level l;
  l.room({0, 0}, 20, 8);
  l.play("noise", {4, 4});
  for (int i = 0; i < 60; ++i) {
    l.audio->update(AudioFrame{l.scene, 1.0 / 60, nullptr});
    l.audio->advance(1.0 / 60);
  }
  CHECK(l.stats().rebuilds == 0);
  CHECK(l.stats().simulations == 0);
  l.run(0.5);  // and now somebody listens
  CHECK(l.stats().rebuilds == 1);
  CHECK(l.stats().simulations > 0);
}

TEST_CASE("audio_d3sound_measured_head") {
  namespace fs = std::filesystem;
  const fs::path assets = fs::path(KINEX_D3SOUND_ASSETS) / "hrtf";
  const auto hear = [&](const char* head, vec2 at) {
    Level l;
    std::string error;
    l.audio->set_root(assets);
    REQUIRE_MESSAGE(l.audio->set_head(head, error), error);
    std::vector<float> before(960);
    l.audio->render(before.data(), 480);  // the bank is read when somebody starts to listen
    AudioPlay p;
    p.clip = "noise";
    p.pos = at;
    p.spatial = p.has_pos = true;
    std::string code;
    std::uint32_t voice = 0;
    REQUIRE(l.audio->play(p, voice, code, error));
    l.audio->update(l.scene);
    std::vector<float> pcm(std::size_t(kHz) / 2 * 2);
    l.audio->render(pcm.data(), kHz / 2);
    return pcm;
  };
  const auto power = [](const std::vector<float>& x, std::size_t ear) {
    double s = 0;
    for (std::size_t i = ear; i < x.size(); i += 2) s += double(x[i]) * x[i];
    return s;
  };
  const char* bank = "sadie-d1-48k.bin";
  const auto right = hear(bank, {8, 0}), left = hear(bank, {-8, 0}), computed = hear("", {8, 0});
  CHECK(power(right, 1) > 2 * power(right, 0));
  CHECK(power(left, 0) > 2 * power(left, 1));
  CHECK(right != computed);
  // Near ears are brighter on a real head; over all sides the loudness is the same.
  double with = 0, without = 0;
  for (const vec2 at : {vec2{8, 0}, vec2{-8, 0}, vec2{0, 8}, vec2{0, -8}, vec2{0, 0}}) {
    const auto a = hear(bank, at), b = hear("", at);
    with += std::log10(power(a, 0) + power(a, 1));
    without += std::log10(power(b, 0) + power(b, 1));
  }
  MESSAGE("measured head against the computed one: ", 10 * (with - without) / 5, " dB");
  CHECK(std::fabs(10 * (with - without) / 5) < 3);

  // Unusable files leave the computed head, and the sound goes on.
  Level l;
  std::string error;
  CHECK_FALSE(l.audio->set_head(bank, error));  // no project folder
  l.audio->set_root(assets);
  CHECK_FALSE(l.audio->set_head("missing.bin", error));
  CHECK_FALSE(l.audio->set_head("../hrtf/sadie-d1-48k.bin", error));
  std::vector<float> pcm(960);
  l.audio->render(pcm.data(), 480);  // somebody listens: files are read at once now
  CHECK_FALSE(l.audio->set_head("SADIE-NOTICE.txt", error));
  CHECK(error.find("HRTF") != std::string::npos);
  CHECK(l.audio->set_head(bank, error));
  CHECK(l.audio->set_head("", error));
}

TEST_CASE("audio_d3sound_strange_numbers") {
  Level l;
  l.box({0, 0}, {1e6f, 1e6f});
  l.box({1e8f, 0}, {1, 1});
  l.box({0, 5}, {0, 1});
  const EntityId bad = l.box({0, 3}, {1, 1});
  l.scene.find(bad)->transform->pos.x = NAN;
  l.scene.find(bad)->transform->scale = {-2, 1};
  l.play("noise", {4, 4});
  l.play("noise", {9e4f, 0});
  for (const vec2 p : {vec2{0, 0}, vec2{1e5f, 1e5f}, vec2{-1e7f, 3}}) {
    l.listen_at(p);
    for (const float x : l.run(0.1)) REQUIRE(std::isfinite(x));
  }
}

#endif  // KINEX_HAS_D3SOUND
