// Kinex audio — the hook through which physics makes sound.
//
// Physics knows what happened (an impact with this impulse between these materials);
// the audio engine decides what it sounds like. Any physics backend can feed it:
//   * D3 Physics emits exact impact/slide events (d3::phys::emitSoundEvents ->
//     d3::ISoundSink); `d3physics_sound_bridge.h` converts them to ContactSound;
//   * backends without sound events (Box2D) get an approximation from Sim: begin
//     contacts with the approach speed measured from the bodies' velocities.
// The receiver (IAudio, audio/engine.h) plays the AudioSource clip of an entity with
// `impact = true`, or, when the listener has `physics_sounds`, a modal impact voice
// synthesized like D3 Physics' impactVoice (a free bar: f1 = 0.1028 c / size).
#pragma once

#include "core/ids.h"
#include "core/vec.h"

namespace d3 {

struct ContactSound {
  enum Kind { Impact, Slide };
  Kind kind = Impact;
  vec2 pos{};                         // m, world
  float impulse = 0;                  // N*s along the normal (Impact), per step (Slide)
  float speed = 0;                    // m/s: approach speed (Impact) or sliding speed (Slide)
  float size_a = 0.5f, size_b = 0.5f;  // m, characteristic size of the two bodies
  EntityId a = kNoEntity, b = kNoEntity;
  // Material acoustics (D3 Physics Material::soundSpeed / lossFactor); <= 0 = unknown.
  float sound_speed_a = 0, sound_speed_b = 0;  // m/s in the solid: sets the pitch
  float loss_a = 0, loss_b = 0;                // internal damping: how fast it rings out
};

class IContactSoundSink {
 public:
  virtual ~IContactSoundSink() = default;
  // Game thread, during the simulation step.
  virtual void on_contact_sound(const ContactSound& c) = 0;
  // True when somebody listens (an AudioSource with impact, or physics_sounds): backends
  // and Sim may skip the work otherwise.
  virtual bool wants_contact_sounds() const = 0;
};

}  // namespace d3
