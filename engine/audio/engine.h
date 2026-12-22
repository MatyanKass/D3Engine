// Kinex audio — the built-in 2D sound backend, "mixer" (game-thread side; the voices,
// components and commands it shares with other backends are in audio/audio_core.h).
//
// Owns the audio-thread Mixer and talks to it only through lock-free rings. Each
// simulation step update() reads the scene (AudioListener, AudioSource, AudioZone),
// recomputes the 2D spatial parameters of the voices that moved and sends them:
//   pan     equal power, pan = dx / sqrt(dx^2 + dy^2 + pan_depth^2), L = cos, R = sin
//           of (pan + 1) pi / 4, so L^2 + R^2 = 1 at every angle;
//   gain    min_distance / d (inverse distance, 1 inside min_distance), smoothstep
//           fade to 0 over the last 20 % before max_distance;
//   air     ISO 9613-1 octave losses over d (seven-band shape) + air shelf above 8 kHz;
//   delay   d / c (if the listener has propagation_delay) + ITD up to 0.66 ms by pan;
//   reverb  send = preset send x zone wet x volume (diffuse field: no 1/r).
//
// Output: SDL3 audio stream (48 kHz stereo float, 10 ms blocks) when open_device()
// succeeds; otherwise the owner renders (render(): offline/headless, deterministic).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "audio/audio_core.h"
#include "audio/mixer.h"

namespace d3::audio {

// Distance law used for spatial voices (exposed for tests).
float distance_gain(float d, float min_distance, float max_distance);
// Equal-power pan gains for a source at (dx, dy) from the listener.
void pan_gains(float dx, float dy, float pan_depth, float& left, float& right, float& pan);

class AudioEngine final : public AudioCore {
 public:
  explicit AudioEngine(int max_voices = 64);
  ~AudioEngine() override;

  const char* backend_name() const override { return "mixer"; }
  double time() const override { return double(mixer_.frames_rendered()) / kRate; }
  void set_headphone_eq(const float gains_db[kBands], bool enabled) { mixer_.output().configure(gains_db, enabled); }
  void set_paused(bool paused);
  Mixer& mixer() { return mixer_; }

 private:
  void mix(float* interleaved, int frames) override { mixer_.render(interleaved, frames); }
  void skip(int frames) override;
  void start(int slot) override;
  void change(int slot, bool force) override;
  void fade_out(int slot, float seconds) override;
  bool send_bus(int bus, float volume) override;
  void reverb_preset_changed(const std::string& name) override;
  void poll() override;
  void mix_stats(Stats& s) const override;
  void before_render() override { flush_backlog(); }
  void after_update(const AudioFrame&) override { flush_backlog(); }

  VoiceParams compute(const GVoice& g);
  bool send_command(const Command& c, bool must);
  void flush_backlog();

  Mixer mixer_;
  Air air_;
  std::vector<VoiceParams> sent_;  // by slot
  std::vector<Command> backlog_;   // must-deliver commands the ring had no room for
  std::uint64_t dropped_ = 0;
  std::map<std::string, FdnConfig> preset_cache_;
  struct AirShape {
    EqTarget eq;
    float shelf[5]{};
    bool shelf_on = false;
  };
  std::unordered_map<std::int64_t, AirShape> air_cache_;  // by distance in cm
  std::vector<float> scratch_;
};

}  // namespace d3::audio
