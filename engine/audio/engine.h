// Kinex audio — the sound engine of a running world (game-thread side).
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

#include <atomic>
#include <filesystem>
#include <unordered_map>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_api.h"
#include "audio/clip.h"
#include "audio/mixer.h"
#include "scene/components.h"

namespace d3 {
class Scene;
}

namespace d3::audio {

struct RoomPreset {
  const char* name;
  float rt60[kBands];
  float mean_free_path;
  float send;  // send amplitude per unit voice volume
};
const RoomPreset* find_preset(const std::string& name);  // nullptr if unknown

// Distance law used for spatial voices (exposed for tests).
float distance_gain(float d, float min_distance, float max_distance);
// Equal-power pan gains for a source at (dx, dy) from the listener.
void pan_gains(float dx, float dy, float pan_depth, float& left, float& right, float& pan);

class AudioEngine final : public IAudio {
 public:
  static constexpr int kSpareSlots = 16;  // stolen/stopped voices fading out
  explicit AudioEngine(int max_voices = 64);
  ~AudioEngine() override;
  AudioEngine(const AudioEngine&) = delete;
  AudioEngine& operator=(const AudioEngine&) = delete;

  // Clip paths resolve inside this folder (resolve_inside); empty = no file access.
  void set_root(std::filesystem::path root) { root_ = std::move(root); }
  // A clip made in memory (procedural sounds, tests): played by `path` like a file.
  // Samples are sanitized (finite, +-16); any rate (resampled to 48 kHz).
  void add_clip(const std::string& path, const Pcm& pcm);

  // Real-time output. False (with error) when there is no audio device / SDL.
  bool open_device(std::string& error);
  void close_device();
  bool device_open() const override { return device_ != nullptr; }

  // Offline: render interleaved stereo at 48 kHz on this thread (streams decode inline).
  void render(float* interleaved, int frames);
  // Headless runtime: render and drop `seconds` of audio so voices progress with the
  // simulation (only when no device is open; fractional frames are carried).
  void advance(double seconds);

  // Game thread, once per simulation step: listener, AudioSource/AudioZone components,
  // positions -> voice parameters; collects finished voices.
  void update(const Scene& scene);
  // Explicit listener when the scene has neither AudioListener nor Camera2D.
  void set_listener(vec2 pos) { listener_default_ = pos; }
  vec2 listener() const { return listener_; }

  void set_headphone_eq(const float gains_db[kBands], bool enabled) { mixer_.output().configure(gains_db, enabled); }
  void set_paused(bool paused);
  Mixer& mixer() { return mixer_; }
  double time() const { return double(mixer_.frames_rendered()) / kRate; }

  // IAudio
  bool play(const AudioPlay& p, std::uint32_t& voice, std::string& error_code, std::string& error) override;
  bool stop(std::uint32_t voice, float fade_s) override;
  int stop_entity(EntityId entity, float fade_s) override;
  int stop_all(float fade_s) override;
  bool set_volume(std::uint32_t voice, float volume) override;
  bool set_pitch(std::uint32_t voice, float pitch) override;
  bool set_bus_volume(const std::string& bus, float volume) override;
  float bus_volume(const std::string& bus) const override;
  bool set_reverb(const std::string& preset, float wet) override;
  std::string reverb_preset() const override { return active_preset_; }
  std::vector<AudioVoiceInfo> voices() const override;
  int max_voices() const override { return max_voices_; }
  std::vector<SoundEnded> take_ended() override;
  void on_contact_sound(const ContactSound& c) override;
  bool wants_contact_sounds() const override { return wants_contacts_; }

  // Synthesized impact (D3 Physics impactVoice): plays a modal voice at pos.
  bool play_modal(const ModalSpec& m, vec2 pos, float volume, int priority, std::uint32_t& voice);
  static ModalSpec impact_voice(float sound_speed, float loss_factor, float size, float impulse);

  struct Stats {
    int voices = 0, audible_slots = 0;
    float load = 0;
    std::uint64_t dropped_commands = 0, contact_sounds = 0;
    std::size_t clip_bytes = 0;
  };
  Stats stats() const;

 private:
  struct GVoice {
    bool used = false;
    bool stopping = false;
    std::string stop_reason;
    std::uint32_t id = 0;
    std::uint64_t order = 0;
    AudioPlay play;
    bool modal = false;
    ModalSpec modal_spec;
    std::shared_ptr<const Clip> clip;
    std::shared_ptr<Stream> stream;
    VoiceParams sent;
    double started = 0;
    float distance = 0;
  };
  bool start_voice(GVoice&& g, std::uint32_t& voice, std::string& code, std::string& error);
  int find_slot(int priority, std::string& code, std::string& error);
  VoiceParams compute(const GVoice& g);
  void send_update(int slot, bool force);
  bool send_command(const Command& c, bool must);
  void flush_backlog();
  void poll();
  std::shared_ptr<const Clip> get_clip(const std::string& path, std::string& code, std::string& error);
  void apply_preset(const std::string& name);
  void decoder_loop();
  void pump_streams_inline();
  GVoice* by_id(std::uint32_t id, int* slot = nullptr);

  int max_voices_;
  Mixer mixer_;
  Air air_;
  std::filesystem::path root_;
  std::vector<GVoice> slots_;
  std::uint32_t next_id_ = 1;
  std::uint64_t next_order_ = 0;
  std::vector<Command> backlog_;  // must-deliver commands the ring had no room for
  std::uint64_t dropped_ = 0, contact_count_ = 0;
  std::map<std::string, std::shared_ptr<const Clip>> clips_;
  std::vector<SoundEnded> ended_;

  // Listener and room.
  vec2 listener_{}, listener_default_{};
  bool propagation_delay_ = true, physics_sounds_ = false;
  float pan_depth_ = 2.0f;
  std::string global_preset_ = "none";
  float global_wet_ = 1.0f;
  std::string active_preset_ = "none";
  float active_wet_ = 1.0f;
  std::map<std::string, FdnConfig> preset_cache_;
  bool wants_contacts_ = false;
  float bus_volume_[4] = {1, 1, 1, 1};  // master, music, sfx, ui

  // Components -> voices.
  struct SourceState {
    std::uint32_t voice = 0;
    std::string clip;
    bool started = false;
  };
  std::map<EntityId, SourceState> sources_;
  std::map<EntityId, AudioSource> impact_sources_;
  struct AirShape {
    EqTarget eq;
    float shelf[5]{};
    bool shelf_on = false;
  };
  std::unordered_map<std::int64_t, AirShape> air_cache_;  // by distance in cm
  std::map<EntityId, vec2> entity_pos_;
  int contacts_this_step_ = 0;
  bool zone_active_ = false;

  // Output.
  void* device_ = nullptr;  // SDL_AudioStream*
  std::vector<float> device_buf_;
  std::vector<float> scratch_;
  double advance_carry_ = 0;
  std::thread decoder_;
  std::mutex streams_mu_;
  std::vector<std::shared_ptr<Stream>> streams_;  // decoder thread pumps these
  std::atomic<bool> decoder_stop_{false};
  friend struct DeviceAccess;
};

}  // namespace d3::audio
