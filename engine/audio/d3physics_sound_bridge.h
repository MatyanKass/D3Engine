// Kinex audio — D3 Physics -> Kinex audio bridge (header-only; include it from the D3
// Physics backend, engine/physics2d/physics_d3.cpp, which has D3 Physics on its include
// path). D3 Physics emits exact impact/slide events (d3::phys::emitSoundEvents into a
// d3::ISoundSink, see D3Physics d3physics/include/d3/physics/sound.h); this sink turns
// each into a d3::ContactSound for the audio engine.
//
// Wiring in the backend (sketch):
//   void set_contact_sound_sink(IContactSoundSink* s) override { bridge_.target = s; }
//   bool emits_contact_sounds() const override { return true; }
//   void step(double dt) override {
//     world_.step(dt);
//     if (bridge_.target && bridge_.target->wants_contact_sounds())
//       d3::phys::emitSoundEvents(world_, materials_, material_count_, bridge_);
//   }
// with bridge_.entity_of = [this](int body) { return entity_of_body_[body]; }.
#pragma once

#include <functional>

#include "audio/contact_sound.h"
#include "d3/core/bridge.h"  // d3::SoundEvent, d3::ISoundSink, d3::Material (D3 Physics)

namespace d3 {

class D3PhysicsSoundBridge final : public ISoundSink {
 public:
  IContactSoundSink* target = nullptr;
  std::function<EntityId(int body)> entity_of;  // D3 Physics body index -> Kinex entity

  void onSoundEvent(const SoundEvent& e) override {
    if (!target) return;
    ContactSound c;
    c.kind = e.kind == SoundEvent::Slide ? ContactSound::Slide : ContactSound::Impact;
    c.pos = {e.x, e.y};
    c.impulse = e.impulse;
    c.speed = e.speed;
    c.size_a = e.sizeA;
    c.size_b = e.sizeB;
    c.a = entity_of && e.bodyA >= 0 ? entity_of(e.bodyA) : kNoEntity;
    c.b = entity_of && e.bodyB >= 0 ? entity_of(e.bodyB) : kNoEntity;
    if (e.materialA) {
      c.sound_speed_a = e.materialA->soundSpeed;
      c.loss_a = e.materialA->lossFactor;
    }
    if (e.materialB) {
      c.sound_speed_b = e.materialB->soundSpeed;
      c.loss_b = e.materialB->lossFactor;
    }
    target->on_contact_sound(c);
  }
};

}  // namespace d3
