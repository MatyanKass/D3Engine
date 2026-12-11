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
