// Kinex (D3 Engine) — the list of sound backends, like physics2d/backends.h for physics.
// A project picks one by name ("audio_backend" in kinex.project.json, or the command
// project.set_audio_backend); commands, components and scripts are the same with all.
//
// The list lives in the engine core and knows no backend. Those built into Kinex register
// in register_builtin_audio_backends() (audio/builtin_backends.h, library d3audio).
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "audio/audio_runtime.h"

namespace d3 {

// Used when a project does not name a backend.
inline constexpr const char* kDefaultAudioBackend = "mixer";

struct AudioBackendInfo {
  std::string name;         // [a-z0-9_-]+, as written in kinex.project.json
  std::string description;  // one line for audio.backends
  std::function<std::unique_ptr<audio::IAudioRuntime>(int max_voices, std::string& error)> create;
};

// False (and logged) on an invalid or duplicate name or a missing factory.
bool register_audio_backend(AudioBackendInfo info);

// Every available backend, sorted by name.
std::vector<AudioBackendInfo> audio_backends();

// The named backend; empty = kDefaultAudioBackend. nullptr and a message if there is none.
std::unique_ptr<audio::IAudioRuntime> make_audio(const std::string& name, int max_voices, std::string& error);

}  // namespace d3
