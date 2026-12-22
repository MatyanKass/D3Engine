// The sound engine inside a running world (Sim): physics impacts play AudioSource clips,
// scripts start sounds and receive SoundEnded, commands see ctx.audio.
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>

#include "audio/backends.h"
#include "audio/builtin_backends.h"
#include "audio/clip.h"
#include "audio/engine.h"
#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "runtime/sim.h"
#include "scene/project.h"
#include "scene/scene.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;

namespace {

struct TempProject {
  fs::path dir;
  TempProject() {
    dir = fs::temp_directory_path() /
          ("kinex_audio_rt_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir / "sfx");
    fs::create_directories(dir / "scripts");
  }
  ~TempProject() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

}  // namespace

static void impacts_scripts_and_commands(const std::string& backend) {
  CAPTURE(backend);
  TempProject tp;
  // A 0.15 s knock, written as a 16-bit WAV inside the project.
  std::vector<float> knock(7200);
  for (std::size_t i = 0; i < knock.size(); ++i)
    knock[i] = 0.5f * float(std::sin(6.2831853 * 300.0 * double(i) / 48000.0)) * float(1.0 - double(i) / 7200.0);
  std::string err;
  REQUIRE(audio::write_wav(tp.dir / "sfx/knock.wav", knock.data(), knock.size(), 1, 48000, 16, err));
  std::ofstream(tp.dir / "scripts/ears.luau") << R"(
    kinex.SoundEnded:Connect(function(voice, entity, reason)
      kinex.scene.create_entity({name = "sound " .. tostring(entity) .. " " .. reason})
    end)
  )";
  // The same event in JavaScript (shared script event bus).
  std::ofstream(tp.dir / "scripts/ears.js") << R"(
    kinex.SoundEnded.connect((voice, entity, reason) => kinex.scene.create_entity({ name: `js sound ${entity} ${reason}` }));
  )";

  Registry reg;
  register_builtin_commands(reg);
  Journal journal(reg);
  Scene scene;
  Project project;
  project.dir = tp.dir;
  project.audio_backend = backend;
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.project = &project;
  ctx.fs_root = tp.dir;
  journal.bind(ctx);

  const EntityId floor = scene.create("Floor");
  scene.find(floor)->transform = Transform2D{};
  scene.find(floor)->collider = Collider2D{};
  scene.find(floor)->collider->half = {10.0f, 0.5f};
  const EntityId crate = scene.create("Crate");
  Entity& c = *scene.find(crate);
  c.transform = Transform2D{};
  c.transform->pos = {2.0f, 2.0f};
  c.body = RigidBody2D{};
  c.collider = Collider2D{};
  AudioSource s;
  s.clip = "sfx/knock.wav";
  s.impact = true;
  s.impact_impulse = 1.0f;
  c.audio_source = s;
  const EntityId ears = scene.create("Ears");
  scene.find(ears)->transform = Transform2D{};
  scene.find(ears)->audio_listener = AudioListener{};
  scene.find(ears)->script = Script{"scripts/ears.luau"};
  const EntityId js_ears = scene.create("JsEars");
  scene.find(js_ears)->script = Script{"scripts/ears.js"};

  Sim sim;
  REQUIRE(sim.attach(ctx, err));
  REQUIRE(ctx.audio != nullptr);
  CHECK(ctx.audio->backend_name() == backend);
  CHECK_FALSE(ctx.audio->device_open());  // headless: Sim renders and drops the audio
  for (int i = 0; i < 150; ++i) sim.step(1.0 / 60.0);
  CHECK(sim.scripts().errors().empty());
  CHECK(sim.audio().stats().contact_sounds >= 1);
  bool heard = false;
  for (const auto& [id, e] : scene.entities()) heard = heard || e.name == "sound " + std::to_string(crate) + " ended";
  CHECK(heard);
  bool heard_js = false;
  for (const auto& [id, e] : scene.entities()) heard_js = heard_js || e.name == "js sound " + std::to_string(crate) + " ended";
  CHECK(heard_js);

  // Commands through the same context while the world runs.
  Result r = reg.call(ctx, "audio.play_at", json{{"clip", "sfx/knock.wav"}, {"pos", {3, 0}}, {"loop", true}},
                      Author::Agent);
  REQUIRE(r.ok);
  r = reg.call(ctx, "audio.list_voices", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["voices"].size() == 1);
  r = reg.call(ctx, "audio.play", json{{"clip", "../outside.wav"}}, Author::Agent);
  CHECK(r.error_code == "InvalidParams");
  sim.detach();
  CHECK(ctx.audio == nullptr);
}

TEST_CASE("audio_in_a_running_world_impacts_scripts_and_commands") {
  register_builtin_audio_backends();
  for (const AudioBackendInfo& b : audio_backends()) impacts_scripts_and_commands(b.name);
}

TEST_CASE("audio_unknown_backend_falls_back_to_the_mixer") {
  Registry reg;
  Scene scene;
  Project project;
  project.audio_backend = "from-the-future";
  Context ctx;
  ctx.registry = &reg;
  ctx.scene = &scene;
  ctx.project = &project;
  Sim sim;
  std::string err;
  REQUIRE(sim.attach(ctx, err));
  CHECK(sim.audio().backend_name() == std::string(kDefaultAudioBackend));
  sim.detach();
}

#ifdef KINEX_HAS_D3SOUND
// The whole way: a project with "audio_backend": "d3sound", a level without a single
// AudioZone, the running world, and what comes out of the speakers.
TEST_CASE("audio_d3sound_world_muffles_behind_walls_and_echoes_in_caves") {
  TempProject tp;
  std::vector<float> hiss(48000);
  std::uint32_t x = 1;
  for (float& v : hiss) v = float((x = x * 1664525u + 1013904223u) >> 16) / 65536.0f - 0.5f;
  std::string err;
  REQUIRE(audio::write_wav(tp.dir / "sfx/hiss.wav", hiss.data(), hiss.size(), 1, 48000, 16, err));
  enum Place { Open, BehindWall, Cave };
  double loud[3], tail[3];
  for (const int place : {Open, BehindWall, Cave}) {
    Registry reg;
    register_builtin_commands(reg);
    Scene scene;
    Project project;
    project.dir = tp.dir;
    project.audio_backend = "d3sound";
    Context ctx;
    ctx.registry = &reg;
    ctx.scene = &scene;
    ctx.project = &project;
    ctx.fs_root = tp.dir;
    const auto box = [&](vec2 pos, vec2 half) {
      const EntityId id = scene.create("Rock");
      scene.find(id)->transform = Transform2D{};
      scene.find(id)->transform->pos = pos;
      scene.find(id)->collider = Collider2D{};
      scene.find(id)->collider->half = half;
    };
    box({0, -1.5f}, {60, 0.5f});  // the ground
    if (place == BehindWall) box({3, 9}, {0.25f, 10});
    if (place == Cave) {
      box({0, 9}, {16, 1});
      box({-15.5f, 4}, {0.5f, 6});
      box({15.5f, 4}, {0.5f, 6});
    }
    const EntityId player = scene.create("Player");
    scene.find(player)->transform = Transform2D{};
    scene.find(player)->audio_listener = AudioListener{};
    const EntityId fall = scene.create("Waterfall");
    scene.find(fall)->transform = Transform2D{};
    scene.find(fall)->transform->pos = {6, 0};
    AudioSource s;
    s.clip = "sfx/hiss.wav";
    s.loop = true;
    scene.find(fall)->audio_source = s;
    Sim sim;
    REQUIRE(sim.attach(ctx, err));
    std::vector<float> block(1600);
    const auto run = [&](int steps) {  // loudness of the last 12 steps
      double e = 0;
      for (int i = 0; i < steps; ++i) {
        sim.step(1.0 / 60.0);
        sim.audio().render(block.data(), 800);
        if (i >= steps - 12)
          for (const float v : block) e += double(v) * v;
      }
      return 10 * std::log10(e / (12 * 1600) + 1e-12);
    };
    run(2);
    loud[place] = run(90);
    sim.audio().stop_all(0);
    tail[place] = run(24) - loud[place];
    sim.detach();
  }
  MESSAGE("loud: open " << loud[Open] << ", behind a wall " << loud[BehindWall] << ", cave " << loud[Cave]
                        << " dB; tail: open " << tail[Open] << ", cave " << tail[Cave] << " dB");
  CHECK(loud[BehindWall] < loud[Open] - 10);
  CHECK(tail[Cave] > tail[Open] + 15);
}
#endif

TEST_CASE("audio_d3physics_impacts_come_from_the_exact_events") {
  register_builtin_physics_backends();
  bool have_d3 = false;
  for (const PhysicsBackendInfo& b : physics_backends()) have_d3 = have_d3 || b.name == "d3physics";
  if (!have_d3) return;  // build without D3 Physics: only the approximation exists
  TempProject tp;
  std::vector<float> knock(4800, 0.25f);
  std::string err;
  REQUIRE(audio::write_wav(tp.dir / "sfx/knock.wav", knock.data(), knock.size(), 1, 48000, 16, err));

  Registry reg;
  register_builtin_commands(reg);
  Journal journal(reg);
  Scene scene;
  Project project;
  project.dir = tp.dir;
  project.physics_backend = "d3physics";
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.project = &project;
  ctx.fs_root = tp.dir;
  journal.bind(ctx);

  const EntityId floor = scene.create("Floor");
  scene.find(floor)->transform = Transform2D{};
  scene.find(floor)->collider = Collider2D{};
  scene.find(floor)->collider->half = {10.0f, 0.5f};
  const EntityId crate = scene.create("Crate");
  Entity& c = *scene.find(crate);
  c.transform = Transform2D{};
  c.transform->pos = {2.0f, 2.0f};
  c.body = RigidBody2D{};
  c.collider = Collider2D{};
  AudioSource s;
  s.clip = "sfx/knock.wav";
  s.impact = true;
  s.impact_impulse = 1.0f;
  c.audio_source = s;
  const EntityId ears = scene.create("Ears");
  scene.find(ears)->transform = Transform2D{};
  scene.find(ears)->audio_listener = AudioListener{};

  Sim sim;
  REQUIRE(sim.attach(ctx, err));
  CHECK(std::string(sim.physics().backend_name()) == "d3physics");
  CHECK(sim.physics().emits_contact_sounds());  // Sim does not approximate
  bool crate_voice = false;
  for (int i = 0; i < 90; ++i) {
    sim.step(1.0 / 60.0);
    for (const AudioVoiceInfo& v : sim.audio().voices()) crate_voice = crate_voice || (v.entity == crate && !v.modal);
  }
  CHECK(sim.audio().stats().contact_sounds >= 1);
  CHECK(crate_voice);  // the crate's own impact clip, played for the crate
  sim.detach();
}
