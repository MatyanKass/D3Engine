// Kinex audio — what commands, scripts and the runtime see of the sound engine.
// Implemented by the sound backends (audio/backends.h, library d3audio); the
// audio.* commands (audio/audio_commands.cpp) only talk to this interface, like
// physics.* talk to IPhysics2D. Game thread only.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "audio/contact_sound.h"
#include "core/ids.h"
#include "core/vec.h"

namespace d3 {

// "master", "music", "sfx", "ui".
inline const std::vector<std::string>& audio_bus_names() {
  static const std::vector<std::string> v{"master", "music", "sfx", "ui"};
  return v;
}
// Room presets of the reverb (D3 Sound FDN): "none", "small_room", "hall", "cave", "outdoor".
inline const std::vector<std::string>& audio_reverb_presets() {
  static const std::vector<std::string> v{"none", "small_room", "hall", "cave", "outdoor"};
  return v;
}

struct AudioPlay {
  std::string clip;          // project-relative .wav / .ogg
  float volume = 1.0f;       // 0..4 amplitude
  float pitch = 1.0f;        // 0.05..8 playback rate
  bool loop = false;
  bool spatial = false;      // positioned: pan + distance + air + delay
  bool stream = false;       // decode progressively (Ogg Vorbis music)
  bool has_pos = false;      // spatial: pos given (else the entity's position)
  vec2 pos{};
  float min_distance = 1.0f;  // m, full volume inside
  float max_distance = 50.0f; // m, silent beyond
  std::string bus = "sfx";    // music | sfx | ui
  int priority = 128;         // 0..255, higher wins when voices run out
  EntityId entity = kNoEntity;  // owner: follows its position, stop_entity, SoundEnded
};

struct AudioVoiceInfo {
  std::uint32_t id = 0;
  std::string clip, bus;
  EntityId entity = kNoEntity;
  float volume = 1, pitch = 1;
  bool loop = false, spatial = false, stream = false, stopping = false, modal = false;
  vec2 pos{};
  float distance = 0;  // m from the listener (spatial)
  int priority = 128;
  double age = 0;      // s since play
};

struct SoundEnded {
  std::uint32_t voice = 0;
  EntityId entity = kNoEntity;
  std::string clip;
  std::string reason;  // "ended" | "stopped" | "stolen"
};

class IAudio : public IContactSoundSink {
 public:
  ~IAudio() override = default;
  virtual const char* backend_name() const = 0;
  // error_code: "InvalidParams" | "NotFound" (file) | "BadAudio" (decode) | "VoiceLimit" | "NoProjectRoot".
  virtual bool play(const AudioPlay& p, std::uint32_t& voice, std::string& error_code, std::string& error) = 0;
  virtual bool stop(std::uint32_t voice, float fade_s) = 0;
  virtual int stop_entity(EntityId entity, float fade_s) = 0;
  virtual int stop_all(float fade_s) = 0;
  virtual bool set_volume(std::uint32_t voice, float volume) = 0;
  virtual bool set_pitch(std::uint32_t voice, float pitch) = 0;
  virtual bool set_bus_volume(const std::string& bus, float volume) = 0;
  virtual float bus_volume(const std::string& bus) const = 0;
  // Preset outside every AudioZone; wet 0..2 scales its sends.
  virtual bool set_reverb(const std::string& preset, float wet) = 0;
  virtual std::string reverb_preset() const = 0;  // the one the listener hears now
  virtual std::vector<AudioVoiceInfo> voices() const = 0;
  virtual int max_voices() const = 0;
  virtual bool device_open() const = 0;
  // Voices that finished since the last call (fed to script SoundEnded).
  virtual std::vector<SoundEnded> take_ended() = 0;
};

}  // namespace d3
