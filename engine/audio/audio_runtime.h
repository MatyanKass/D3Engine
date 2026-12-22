// Kinex audio — a sound backend as the runtime (Sim, World, kinex run) sees it: IAudio plus
// output, the per-step update and offline rendering. Backends are listed in audio/backends.h.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include "audio/audio_api.h"

namespace d3 {
class Scene;
class ICellSim;

namespace audio {

struct Pcm;

// One simulation step, after physics and scripts.
struct AudioFrame {
  const Scene& scene;
  double dt = 1.0 / 60.0;           // s
  const ICellSim* cells = nullptr;  // the running cell world, if any
};

class IAudioRuntime : public IAudio {
 public:
  // Clip paths resolve inside this folder (resolve_inside); empty = no file access.
  virtual void set_root(std::filesystem::path root) = 0;
  // Hear direct sound through a measured head (HRTF bank, project-relative path; "" = the
  // computed one). False (with error) when the backend has none or the file is unusable.
  virtual bool set_head(const std::string& path, std::string& error) = 0;
  // A clip made in memory (procedural sounds, tests): played by `path` like a file.
  // Samples are sanitized (finite, +-16); any rate (resampled to 48 kHz).
  virtual void add_clip(const std::string& path, const Pcm& pcm) = 0;

  // Real-time output. False (with error) when there is no audio device / SDL.
  virtual bool open_device(std::string& error) = 0;
  virtual void close_device() = 0;
  // Offline: render interleaved stereo at 48 kHz on this thread (streams decode inline).
  virtual void render(float* interleaved, int frames) = 0;
  // Headless runtime: let `seconds` pass unheard so voices progress with the simulation
  // (only when no device is open; fractional frames are carried).
  virtual void advance(double seconds) = 0;
  // Game thread, once per simulation step: listener, AudioSource/AudioZone components,
  // positions -> voices; collects finished voices.
  virtual void update(const AudioFrame& frame) = 0;
  void update(const Scene& scene) { update(AudioFrame{scene}); }
  virtual double time() const = 0;  // s rendered so far

  struct Stats {
    int voices = 0, audible_slots = 0;
    float load = 0;
    std::uint64_t dropped_commands = 0, contact_sounds = 0;
    std::size_t clip_bytes = 0;
  };
  virtual Stats stats() const = 0;
};

}  // namespace audio
}  // namespace d3
