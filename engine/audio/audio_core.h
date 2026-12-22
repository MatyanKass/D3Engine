// Kinex audio — what every sound backend shares, on the game thread: voices with ids,
// priorities and stealing, the clip cache and streams, the scene components
// (AudioListener, AudioSource, AudioZone), contact sounds, the output device and the
// headless clock. A backend only turns a voice (position, volume, pitch) into sound:
//   AudioEngine   (audio/engine.h)         the built-in 2D mixer, "mixer";
//   D3SoundAudio  (audio/d3sound_audio.h)  the D3 Sound library, "d3sound".
// So commands, scripts and SoundEnded behave the same with both.
#pragma once

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_runtime.h"
#include "audio/clip.h"
#include "audio/mixer.h"
#include "scene/components.h"

namespace d3::audio {

struct RoomPreset {
  const char* name;
  float rt60[kBands];
  float mean_free_path;
  float send;  // send amplitude per unit voice volume
};
const RoomPreset* find_preset(const std::string& name);  // nullptr if unknown
int bus_index(const std::string& bus);                   // music 0, sfx 1, ui 2; -1 = unknown

class AudioCore : public IAudioRuntime {
 public:
  static constexpr int kSpareSlots = 16;  // stolen/stopped voices fading out
  AudioCore(const AudioCore&) = delete;
  AudioCore& operator=(const AudioCore&) = delete;

  // IAudioRuntime
  void set_root(std::filesystem::path root) override { root_ = std::move(root); }
  bool set_head(const std::string& path, std::string& error) override;
  void add_clip(const std::string& path, const Pcm& pcm) override;
  bool open_device(std::string& error) override;
  void close_device() override;
  bool device_open() const override { return device_ != nullptr; }
  void render(float* interleaved, int frames) override;
  void advance(double seconds) override;
  using IAudioRuntime::update;
  void update(const AudioFrame& frame) override;
  Stats stats() const override;

  // Explicit listener when the scene has neither AudioListener nor Camera2D.
  void set_listener(vec2 pos) { listener_default_ = pos; }
  vec2 listener() const { return listener_; }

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

  // Synthesized impact (D3 Physics impactVoice): plays a modal voice at pos. a, b: what was struck.
  bool play_modal(const ModalSpec& m, vec2 pos, float volume, int priority, std::uint32_t& voice,
                  EntityId a = kNoEntity, EntityId b = kNoEntity);
  static ModalSpec impact_voice(float sound_speed, float loss_factor, float size, float impulse);

 protected:
  // A file of the project; false (with error) when it is outside or missing.
  bool project_file(const std::string& path, std::filesystem::path& full, std::string& error) const;
  explicit AudioCore(int max_voices);
  // Every backend's destructor must call close_device() first: the device thread calls mix().

  struct GVoice {
    bool used = false;
    bool stopping = false;
    std::string stop_reason;
    std::uint32_t id = 0;
    std::uint64_t order = 0;
    AudioPlay play;
    bool modal = false;
    ModalSpec modal_spec;
    EntityId struck[2] = {kNoEntity, kNoEntity};  // modal: the entities that touched
    std::shared_ptr<const Clip> clip;
    std::shared_ptr<Stream> stream;
    double started = 0;
    float distance = 0;
  };

  // ---- What a backend implements ----
  // Audio thread (or render()): `frames` interleaved stereo frames, at most kBlock.
  virtual void mix(float* interleaved, int frames) = 0;
  // The same time passes, nobody hears it.
  virtual void skip(int frames) = 0;
  // Slot `slot` of slots_ was filled: start it from the next block / its volume, pitch,
  // position or the listener changed / fade it out and end it.
  virtual void start(int slot) = 0;
  virtual void change(int slot, bool force) = 0;
  virtual void fade_out(int slot, float seconds) = 0;
  virtual bool send_bus(int bus, float volume) = 0;  // -1 = master
  virtual void reverb_preset_changed(const std::string& name) = 0;
  // Report finished voices through finish_voice().
  virtual void poll() = 0;
  virtual void mix_stats(Stats& s) const = 0;
  virtual void before_render() {}
  virtual void clip_loaded(Clip&) {}                // may take the samples over
  virtual void scene_changed(const AudioFrame&) {}  // listener and zone are known, voices not moved yet
  virtual void after_update(const AudioFrame&) {}

  void finish_voice(int slot, std::uint32_t id, bool ended);
  const std::string& global_room() const { return global_preset_; }  // audio.set_reverb, outside every zone

  int max_voices_;
  std::vector<GVoice> slots_;

  // Listener and room.
  vec2 listener_{}, listener_default_{};
  EntityId listener_entity_ = kNoEntity;  // the one with AudioListener, if any
  bool propagation_delay_ = true, physics_sounds_ = false;
  float pan_depth_ = 2.0f;
  std::string active_preset_ = "none";
  float active_wet_ = 1.0f;
  bool zone_active_ = false;

 private:
  bool start_voice(GVoice&& g, std::uint32_t& voice, std::string& code, std::string& error);
  int find_slot(int priority, std::string& code, std::string& error);
  void refresh(int slot, bool force);
  std::shared_ptr<const Clip> get_clip(const std::string& path, std::string& code, std::string& error);
  void decoder_loop();
  void pump_streams_inline();
  GVoice* by_id(std::uint32_t id, int* slot = nullptr);

  std::filesystem::path root_;
  std::uint32_t next_id_ = 1;
  std::uint64_t next_order_ = 0;
  std::uint64_t contact_count_ = 0;
  std::map<std::string, std::shared_ptr<const Clip>> clips_;
  std::vector<SoundEnded> ended_;
  std::string global_preset_ = "none";
  float global_wet_ = 1.0f;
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
  std::map<EntityId, vec2> entity_pos_;
  int contacts_this_step_ = 0;

  // Output.
  void* device_ = nullptr;  // SDL_AudioStream*
  std::vector<float> device_buf_;
  double advance_carry_ = 0;
  std::thread decoder_;
  std::mutex streams_mu_;
  std::vector<std::shared_ptr<Stream>> streams_;  // decoder thread pumps these
  std::atomic<bool> decoder_stop_{false};
  friend struct DeviceAccess;
};

}  // namespace d3::audio
