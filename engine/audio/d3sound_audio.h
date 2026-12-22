// Kinex audio — the D3 Sound backend, "d3sound" (MatyanKass/D3Sound, native/): walls
// muffle, sound bends around corners, every place echoes the way its geometry says.
// The voices, components and commands are those of audio/audio_core.h; the scene becomes
// acoustic geometry in audio/acoustic_geometry.h.
//
// Two modes. A headless world (playtests, `kinex shot`) only needs voices to end on time:
// no geometry, no reverb, nothing is mixed. The first render() or open_device() switches
// to the real thing for good. render() without a device computes the rooms on the calling
// thread, so an offline export is the same bit for bit; with a device worker threads do it.
#pragma once

#include <memory>

#include "audio/audio_core.h"

namespace d3::audio {

struct D3SoundStats {
  int still = 0, moving = 0;    // shapes that are heard
  int rebuilds = 0;             // of the level's acoustic mesh
  int rooms = 0, simulations = 0;  // reverb fields in use / computed so far
  float rt60 = 0;               // s, of the last computed field at 1 kHz
};

std::unique_ptr<IAudioRuntime> make_d3sound_audio(int max_voices, std::string& error);

// For tests and tools; false if `audio` is another backend.
bool d3sound_stats(const IAudioRuntime& audio, D3SoundStats& out);
// Losses of a voice on the way through walls (dB, mean of the bands). False: no such voice.
bool d3sound_occlusion(const IAudioRuntime& audio, std::uint32_t voice, float& db);

}  // namespace d3::audio
