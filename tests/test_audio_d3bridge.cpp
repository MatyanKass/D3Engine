// D3 Physics SoundEvent -> Kinex ContactSound -> audio engine (built only when D3
// Physics' headers are present at KINEX_D3PHYSICS_DIR).
#include <doctest/doctest.h>

#include "audio/d3physics_sound_bridge.h"
#include "audio/engine.h"
#include "scene/scene.h"

TEST_CASE("audio_d3physics_events_drive_impact_sounds") {
  d3::audio::AudioEngine engine(8);
  d3::Scene scene;
  const d3::EntityId ears = scene.create("Ears");
  scene.find(ears)->audio_listener = d3::AudioListener{true, true, 2.0f};
  engine.update(scene);
  REQUIRE(engine.wants_contact_sounds());

  d3::D3PhysicsSoundBridge bridge;
  bridge.target = &engine;
  bridge.entity_of = [](int body) { return d3::EntityId(100 + body); };
  const d3::Material* steel = &d3::builtinMaterials()[d3::kSteel];
  d3::SoundEvent e;
  e.kind = d3::SoundEvent::Impact;
  e.x = 1.0f;
  e.y = 0.5f;
  e.impulse = 2.0f;
  e.sizeA = 0.3f;
  e.sizeB = 3.0f;
  e.bodyA = 1;
  e.bodyB = 2;
  e.materialA = e.materialB = steel;
  d3::ISoundSink& sink = bridge;
  sink.onSoundEvent(e);
  const auto voices = engine.voices();
  REQUIRE(voices.size() == 1);
  CHECK(voices[0].modal);
  CHECK(voices[0].pos.x == doctest::Approx(1.0));
  // Slides are delivered but do not start impact voices.
  e.kind = d3::SoundEvent::Slide;
  sink.onSoundEvent(e);
  CHECK(engine.voices().size() == 1);
}

#ifdef KINEX_HAS_D3PHYSICS
// The D3 Physics backend itself emits the exact events (emitSoundEvents) through the bridge.
#include <algorithm>
#include <vector>

#include "physics2d/physics_d3.h"

namespace {

struct Recorder final : d3::IContactSoundSink {
  bool wants = true;
  std::vector<d3::ContactSound> got;
  void on_contact_sound(const d3::ContactSound& c) override { got.push_back(c); }
  bool wants_contact_sounds() const override { return wants; }
};

// Floor, a crate dropped on it, and a compound body (no collider of its own; a collider-only child).
struct DropScene {
  d3::Scene s;
  d3::EntityId floor, crate, compound, part;
  DropScene() {
    using namespace d3;
    floor = s.create("Floor");
    s.find(floor)->transform = Transform2D{};
    s.find(floor)->collider = Collider2D{};
    s.find(floor)->collider->half = {10.0f, 0.5f};
    crate = s.create("Crate");
    s.find(crate)->transform = Transform2D{};
    s.find(crate)->transform->pos = {0.0f, 2.0f};
    s.find(crate)->body = RigidBody2D{};
    s.find(crate)->collider = Collider2D{};
    compound = s.create("Compound");
    s.find(compound)->transform = Transform2D{};
    s.find(compound)->transform->pos = {4.0f, 3.0f};
    s.find(compound)->body = RigidBody2D{};
    part = s.create("Part", compound);
    s.find(part)->transform = Transform2D{};
    s.find(part)->collider = Collider2D{};
  }
};

std::uint64_t run(d3::IPhysics2D& p, const d3::Scene& s, int steps) {
  std::string err;
  REQUIRE(p.build(s, err));
  for (int i = 0; i < steps; ++i) p.step(1.0 / 60.0);
  return p.state_hash();
}

}  // namespace

TEST_CASE("audio_d3physics_backend_emits_exact_impacts_with_entities") {
  DropScene d;
  auto p = d3::make_physics_d3();
  CHECK(p->emits_contact_sounds());
  Recorder rec;
  p->set_contact_sound_sink(&rec);
  run(*p, d.s, 120);
  bool crate_hit = false, part_hit = false;
  for (const d3::ContactSound& c : rec.got) {
    if (c.kind != d3::ContactSound::Impact) continue;
    CHECK(c.impulse > 0.0f);
    const auto pair = std::minmax(c.a, c.b);
    crate_hit = crate_hit || pair == std::minmax(d.crate, d.floor);
    // The compound body sounds as the collider that touched: the child, not its owner.
    part_hit = part_hit || pair == std::minmax(d.part, d.floor);
    CHECK(c.a != d.compound);
    CHECK(c.b != d.compound);
  }
  CHECK(crate_hit);
  CHECK(part_hit);

  // Nobody listening: no work, no events.
  Recorder deaf;
  deaf.wants = false;
  auto q = d3::make_physics_d3();
  q->set_contact_sound_sink(&deaf);
  run(*q, d.s, 120);
  CHECK(deaf.got.empty());
}

TEST_CASE("audio_d3physics_sounds_do_not_change_the_state_and_clones_are_silent") {
  DropScene d;
  auto quiet = d3::make_physics_d3();
  auto loud = d3::make_physics_d3();
  Recorder rec;
  loud->set_contact_sound_sink(&rec);
  // 20 steps: both bodies are still falling, the impacts come later.
  CHECK(run(*quiet, d.s, 20) == run(*loud, d.s, 20));
  CHECK(rec.got.empty());
  // A clone (predict) carries no sink: stepping it makes no sound, the original still does.
  auto copy = loud->clone();
  REQUIRE(copy);
  for (int i = 0; i < 120; ++i) copy->step(1.0 / 60.0);
  CHECK(rec.got.empty());
  for (int i = 0; i < 120; ++i) {
    loud->step(1.0 / 60.0);
    quiet->step(1.0 / 60.0);
  }
  CHECK_FALSE(rec.got.empty());
  // Listening does not touch the simulation: same bits as the silent world and the clone.
  CHECK(loud->state_hash() == quiet->state_hash());
  CHECK(loud->state_hash() == copy->state_hash());
}
#endif
