// What every sound backend must do the same way: voices, ids, stealing, SoundEnded,
// components, commands' errors, the distance law. Runs for each registered backend.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "audio/backends.h"
#include "audio/builtin_backends.h"
#include "audio/clip.h"
#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "scene/project.h"
#include "scene/scene.h"

using namespace d3;
using namespace d3::audio;
using nlohmann::json;

namespace {

constexpr int kHz = 48000;

std::vector<AudioBackendInfo> all() {
  register_builtin_audio_backends();
  return audio_backends();
}

std::unique_ptr<IAudioRuntime> make(const std::string& name, int voices = 16) {
  std::string error;
  auto a = make_audio(name, voices, error);
  INFO(error);
  REQUIRE(a);
  return a;
}

Pcm tone(double hz, double seconds, int channels = 1, float amp = 0.5f) {
  Pcm p;
  p.rate = kHz;
  p.channels = channels;
  for (int i = 0; i < int(seconds * kHz); ++i)
    for (int c = 0; c < channels; ++c) p.samples.push_back(amp * float(std::sin(6.283185307 * hz * i / kHz)));
  return p;
}

std::vector<float> render(IAudioRuntime& a, double seconds) {
  std::vector<float> out(std::size_t(seconds * kHz) * 2);
  a.render(out.data(), int(out.size() / 2));
  return out;
}

// The world runs `seconds`: 60 steps a second with an update in each.
std::vector<float> run(IAudioRuntime& a, const Scene& s, double seconds) {
  std::vector<float> out;
  for (int i = 0; i < int(std::lround(seconds * 60)); ++i) {
    a.update(s);
    const std::vector<float> b = render(a, 1.0 / 60);
    out.insert(out.end(), b.begin(), b.end());
  }
  return out;
}

// RMS of a channel over the last `seconds`.
double level(const std::vector<float>& x, int channel, double seconds = 0.2) {
  const std::size_t n = std::min(x.size() / 2, std::size_t(seconds * kHz));
  double e = 0;
  for (std::size_t i = x.size() / 2 - n; i < x.size() / 2; ++i) e += double(x[2 * i + std::size_t(channel)]) * x[2 * i + std::size_t(channel)];
  return std::sqrt(e / double(std::max<std::size_t>(1, n)));
}

std::uint32_t play(IAudio& a, const AudioPlay& p) {
  std::uint32_t v = 0;
  std::string code, error;
  const bool ok = a.play(p, v, code, error);
  INFO(code << ": " << error);
  REQUIRE(ok);
  return v;
}

AudioPlay flat(const std::string& clip, bool loop = false) {
  AudioPlay p;
  p.clip = clip;
  p.loop = loop;
  return p;
}

AudioPlay at(const std::string& clip, vec2 pos, bool loop = true) {
  AudioPlay p = flat(clip, loop);
  p.spatial = p.has_pos = true;
  p.pos = pos;
  p.max_distance = 1000;
  return p;
}

}  // namespace

TEST_CASE("audio_backends_registry") {
  const auto list = all();
  REQUIRE(!list.empty());
  CHECK(std::any_of(list.begin(), list.end(), [](const auto& b) { return b.name == kDefaultAudioBackend; }));
#ifdef KINEX_HAS_D3SOUND
  CHECK(std::any_of(list.begin(), list.end(), [](const auto& b) { return b.name == "d3sound"; }));
#endif
  std::string error;
  CHECK(std::string(make_audio("", 8, error)->backend_name()) == kDefaultAudioBackend);
  CHECK(make_audio("no-such", 8, error) == nullptr);
  CHECK(error.find("no-such") != std::string::npos);
  CHECK_FALSE(register_audio_backend({"Bad Name", "", list[0].create}));
  CHECK_FALSE(register_audio_backend({list[0].name, "duplicate", list[0].create}));
}

TEST_CASE("audio_backends_command_switches_and_undoes") {
  all();
  Registry reg;
  register_builtin_commands(reg);
  Journal journal(reg);
  Scene scene;
  Project project;
  project.dir = "/virtual/project";
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.project = &project;
  journal.bind(ctx);
  Result r = reg.call(ctx, "audio.backends", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["project_backend"] == kDefaultAudioBackend);
  CHECK(r.value["available"].size() == audio_backends().size());
  CHECK_FALSE(r.value.contains("backend"));  // no running world
  r = reg.call(ctx, "project.set_audio_backend", json{{"backend", "no-such"}}, Author::Agent);
  CHECK(r.error_code == "NotFound");
  const std::string other = audio_backends().front().name;
  const auto epoch = ctx.scene_epoch;
  r = reg.call(ctx, "project.set_audio_backend", json{{"backend", other}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(project.audio_backend == other);
  CHECK(ctx.scene_epoch != epoch);  // the running world restarts
  REQUIRE(journal.undo().ok);
  CHECK(project.audio_backend.empty());
}

TEST_CASE("audio_backends_project_file_keeps_the_choice") {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("kinex_ab_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  Project p, q;
  p.dir = dir;
  std::string error;
  REQUIRE(save_project_file(p, error));
  REQUIRE(load_project_file(dir, q, error));
  CHECK(q.audio_backend.empty());
  p.audio_backend = "d3sound";
  p.audio_head = "sfx/head.bin";
  REQUIRE(save_project_file(p, error));
  REQUIRE(load_project_file(dir, q, error));
  CHECK(q.audio_backend == "d3sound");
  CHECK(q.audio_head == "sfx/head.bin");
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio_backends_voices_end_on_time_headless_and_rendered") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    for (const bool heard : {false, true}) {
      auto a = make(b.name);
      a->add_clip("half", tone(400, 0.5));
      Scene s;
      if (heard) render(*a, 0.01);
      a->update(s);
      const std::uint32_t v1 = play(*a, flat("half")), v2 = play(*a, at("half", {3, 0}, false));
      AudioPlay fast = flat("half");
      fast.pitch = 2;
      const std::uint32_t v3 = play(*a, fast);
      CHECK(a->voices().size() == 3);
      double t1 = 0, t2 = 0, t3 = 0;
      for (int i = 1; i <= 60; ++i) {
        a->update(s);
        if (heard) render(*a, 1.0 / 60);
        else a->advance(1.0 / 60);
        for (const SoundEnded& e : a->take_ended()) {
          CHECK(e.reason == "ended");
          (e.voice == v1 ? t1 : e.voice == v2 ? t2 : t3) = i / 60.0;
        }
      }
      CHECK(t1 == doctest::Approx(0.5).epsilon(0.1));
      CHECK(t2 == doctest::Approx(0.51).epsilon(0.1));
      CHECK(t3 == doctest::Approx(0.25).epsilon(0.15));
      CHECK(v3 > v2);
      CHECK(a->voices().empty());
      CHECK(a->time() == doctest::Approx(heard ? 1.01 : 1.0).epsilon(0.001));
    }
  }
}

TEST_CASE("audio_backends_sound_without_update") {  // the splash screen, tools
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name);
    a->add_clip("t", tone(500, 1));
    play(*a, flat("t"));
    CHECK(level(render(*a, 0.4), 0) == doctest::Approx(0.5 * 0.7071 * 0.7071).epsilon(0.05));
  }
}

TEST_CASE("audio_backends_buses_volume_and_stop") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name);
    a->add_clip("t", tone(500, 1, 2));
    AudioPlay p = flat("t", true);
    p.bus = "music";
    const std::uint32_t v = play(*a, p);
    const double full = level(render(*a, 0.5), 0);
    CHECK(full == doctest::Approx(0.3535).epsilon(0.03));  // stereo music is not touched
    CHECK(a->set_bus_volume("music", 0.5f));
    CHECK(level(render(*a, 0.5), 0) == doctest::Approx(full / 2).epsilon(0.03));
    CHECK(a->set_bus_volume("master", 0.5f));
    CHECK(level(render(*a, 0.5), 1) == doctest::Approx(full / 4).epsilon(0.03));
    CHECK(a->bus_volume("music") == 0.5f);
    CHECK_FALSE(a->set_bus_volume("drums", 1));
    CHECK(a->set_volume(v, 2));
    Scene s;
    CHECK(level(run(*a, s, 0.5), 1) == doctest::Approx(full / 2).epsilon(0.03));
    CHECK(a->stop(v, 0.1f));
    CHECK(a->stop(v, 0.1f));  // again: harmless
    render(*a, 0.4);
    CHECK(level(render(*a, 0.3), 0) < 1e-4);
    const auto ended = a->take_ended();
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].reason == "stopped");
    CHECK_FALSE(a->stop(v, 0));
  }
}

TEST_CASE("audio_backends_errors_and_stealing") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name, 4);
    a->add_clip("t", tone(500, 2));
    std::uint32_t v = 0;
    std::string code, error;
    CHECK_FALSE(a->play(flat("nothing.wav"), v, code, error));
    CHECK(code == "NoProjectRoot");
    AudioPlay bad = flat("t");
    bad.volume = NAN;
    CHECK_FALSE(a->play(bad, v, code, error));
    CHECK(code == "InvalidParams");
    AudioPlay p = flat("t", true);
    p.priority = 100;
    const std::uint32_t first = play(*a, p);
    for (int i = 0; i < 3; ++i) play(*a, p);
    p.priority = 50;
    CHECK_FALSE(a->play(p, v, code, error));
    CHECK(code == "VoiceLimit");
    p.priority = 200;
    play(*a, p);  // nothing has sounded yet: the victim just goes away
    render(*a, 0.2);
    auto ended = a->take_ended();
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].voice == first);
    CHECK(ended[0].reason == "stolen");
    play(*a, p);  // and one that does sound
    render(*a, 0.2);
    ended = a->take_ended();
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].reason == "stolen");
    CHECK(a->stop_all(0) == 4);
    render(*a, 0.2);
    CHECK(a->take_ended().size() == 4);
    CHECK(a->stats().voices == 0);
  }
}

TEST_CASE("audio_backends_pan_and_distance_law") {
  // Both ears together, at 500 Hz: the game's law, whatever the head does to the balance.
  for (const auto& b : all()) {
    CAPTURE(b.name);
    double reference = 0;
    for (const float d : {0.0f, 1.0f, 2.0f, 5.0f, 20.0f, 60.0f, 90.0f, 120.0f}) {
      CAPTURE(d);
      auto a = make(b.name);
      a->add_clip("t", tone(500, 1));
      Scene s;
      AudioPlay p = at("t", {d, 0});
      p.min_distance = 2;
      p.max_distance = 100;
      play(*a, p);
      const auto out = run(*a, s, 0.8);
      const double l = level(out, 0), r = level(out, 1), both = std::sqrt(l * l + r * r);
      if (d == 0) {
        reference = both;
        CHECK(both == doctest::Approx(0.3535).epsilon(0.08));
        CHECK(l == doctest::Approx(r).epsilon(0.01));
        continue;
      }
      CHECK(r >= l);
      const double fade = d <= 80 ? 1 : d >= 100 ? 0 : 0.5;
      const double want = std::min(1.0, 2.0 / d) * fade;
      if (want == 0) CHECK(both < 1e-4);
      else CHECK(20 * std::log10(both / reference / want) == doctest::Approx(0).scale(1).epsilon(2.0));  // +-2 dB
    }
  }
}

TEST_CASE("audio_backends_scene_components") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name);
    a->add_clip("t", tone(500, 1));
    a->add_clip("u", tone(700, 1));
    Scene s;
    const EntityId ears = s.create("Ears"), fire = s.create("Fire");
    s.find(ears)->transform = Transform2D{};
    s.find(ears)->audio_listener = AudioListener{};
    s.find(fire)->transform = Transform2D{};
    s.find(fire)->transform->pos = {-4, 0};
    AudioSource src;
    src.clip = "t";
    src.loop = true;
    s.find(fire)->audio_source = src;
    auto out = run(*a, s, 0.5);
    REQUIRE(a->voices().size() == 1);
    CHECK(a->voices()[0].entity == fire);
    CHECK(a->voices()[0].distance == doctest::Approx(4));
    CHECK(level(out, 0) > 1.2 * level(out, 1));
    s.find(fire)->transform->pos = {4, 0};  // moved: heard from the other side
    out = run(*a, s, 0.8);
    CHECK(level(out, 1) > 1.2 * level(out, 0));
    s.find(fire)->audio_source->clip = "u";  // another clip: starts over
    run(*a, s, 0.3);
    CHECK(a->voices().size() == 1);
    CHECK(a->voices()[0].clip == "u");
    s.destroy(fire);
    run(*a, s, 0.3);
    CHECK(a->voices().empty());
    CHECK(a->take_ended().size() == 2);
  }
}

TEST_CASE("audio_backends_streams_and_impacts") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name);
    a->set_root(std::filesystem::path(KINEX_SOURCE_DIR) / "tests/data/audio");
    AudioPlay p = flat("tone440_44k1.ogg");
    p.stream = true;
    p.bus = "music";
    play(*a, p);
    auto out = render(*a, 1.0);
    CHECK(level(out, 0) > 0.05);
    render(*a, 1.0);
    auto ended = a->take_ended();
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].reason == "ended");
    p.loop = true;
    play(*a, p);
    render(*a, 4.0);
    CHECK(level(render(*a, 0.5), 0) > 0.05);
    CHECK(a->take_ended().empty());
    a->stop_all(0);
    render(*a, 0.1);
    a->take_ended();

    Scene s;
    const EntityId ears = s.create("Ears");
    s.find(ears)->audio_listener = AudioListener{true, true, 2.0f};
    a->update(s);
    CHECK(a->wants_contact_sounds());
    ContactSound c;
    c.a = 50;
    c.b = 51;
    c.impulse = 3;
    c.size_a = 0.4f;
    c.size_b = 2;
    c.sound_speed_a = c.sound_speed_b = 5000;
    c.loss_a = c.loss_b = 0.001f;
    c.pos = {-2, 1};
    a->on_contact_sound(c);
    REQUIRE(a->voices().size() == 1);
    CHECK(a->voices()[0].modal);
    out = run(*a, s, 0.3);
    CHECK(level(out, 0) > 0.01);
    run(*a, s, 4.0);
    CHECK(a->voices().empty());
  }
}

TEST_CASE("audio_backends_offline_render_repeats_bit_for_bit") {
  for (const auto& b : all()) {
    CAPTURE(b.name);
    std::vector<float> first;
    for (int pass = 0; pass < 2; ++pass) {
      auto a = make(b.name);
      a->add_clip("t", tone(500, 0.3));
      Scene s;
      const EntityId floor = s.create("Floor");
      s.find(floor)->transform = Transform2D{};
      s.find(floor)->transform->pos = {0, -2};
      s.find(floor)->collider = Collider2D{};
      s.find(floor)->collider->half = {10, 1};
      play(*a, at("t", {3, 1}));
      play(*a, at("t", {-6, 0}, false));
      const auto out = run(*a, s, 1.2);
      for (const float x : out) REQUIRE(std::isfinite(x));
      if (pass == 0) first = out;
      else CHECK(std::memcmp(first.data(), out.data(), out.size() * sizeof(float)) == 0);
    }
  }
}

TEST_CASE("audio_backends_device_with_the_dummy_driver") {
#ifdef _WIN32
  _putenv_s("SDL_AUDIO_DRIVER", "dummy");
#else
  setenv("SDL_AUDIO_DRIVER", "dummy", 1);
#endif
  for (const auto& b : all()) {
    CAPTURE(b.name);
    auto a = make(b.name);
    std::string error;
    if (!a->open_device(error)) {
      MESSAGE("no SDL audio in this build/machine: " << error);
      return;
    }
    a->add_clip("t", tone(500, 0.1));
    play(*a, flat("t"));  // no update(): sounds at once
    bool ended = false;
    for (int i = 0; i < 300 && !ended; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      ended = !a->take_ended().empty();
    }
    CHECK(ended);
    Scene s;
    play(*a, at("t", {2, 0}));
    for (int i = 0; i < 30; ++i) {
      a->update(s);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(a->voices().size() == 1);
    a->close_device();
    CHECK_FALSE(a->device_open());
  }
}
