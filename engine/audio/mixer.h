// Kinex audio — the audio-thread core (D3SoundMC Mixer + Source, adapted to 2D).
//
// Threads: the game thread prepares complete, immutable voice parameters (gains per
// ear, ear delays, the air-absorption octave shape, the air shelf, the reverb send)
// and sends them as commands through a lock-free SPSC ring; the audio thread applies
// them at the start of each block and glides toward them sample by sample. The audio
// thread never allocates, locks or touches the scene. Finished voices come back as
// events through a second ring; only then does the game thread release their clip.
//
// Per voice (spatial): source PCM (pitch via the D3 Sound sinc banks; clips are already
// at 48 kHz, so pitch 1 reads them directly) -> seven-band air EQ + air shelf above
// 8 kHz -> history ring -> per-ear fractional delay (propagation + ITD, the mod's
// smoothing: 60 ms common glide, 2 x 3 ms ITD poles with slew limit) -> ear gains
// (equal-power pan x distance) -> output, and -> reverb send. Non-spatial voices
// (music, UI) keep their stereo image. Then: Fdn room tail -> OutputStage limiter.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "audio/dsp.h"
#include "audio/fdn.h"
#include "audio/output_stage.h"

namespace d3::audio {

struct Clip;
class Stream;

inline constexpr int kBusCount = 3;  // music, sfx, ui (master = output volume)
enum class Bus : std::uint8_t { Music = 0, Sfx = 1, Ui = 2 };
inline constexpr int kModes = 4;

// Everything the audio thread needs for one voice, prepared on the game thread.
struct VoiceParams {
  float gain_l = 0, gain_r = 0;    // amplitude per ear (spatial) or channel (non-spatial)
  float delay_l = 0, delay_r = 0;  // s, propagation + interaural (spatial only)
  float send = 0;                  // reverb send amplitude
  float pitch = 1;                 // playback rate factor
  EqTarget eq;                     // air absorption octave shape (spatial)
  float shelf[5]{};                // air shelf section (spatial), when shelf_on
  bool shelf_on = false;
  bool spatial = false;
};

// Impact sound synthesized from physics (D3 Physics impactVoice model): decaying sines.
struct ModalSpec {
  float freq[kModes]{};   // Hz
  float decay[kModes]{};  // 1/s, amplitude exp(-decay t)
  float gain[kModes]{};   // amplitude at t = 0
};

struct Command {
  enum Kind : std::uint8_t { Play, Update, Stop, StopAll, SetBus, SetPaused, SetWet, SetMaster };
  Kind kind = Update;
  std::uint16_t slot = 0;
  std::uint32_t id = 0;
  const Clip* clip = nullptr;  // Play: one of clip / stream / modal
  Stream* stream = nullptr;
  bool modal = false;
  ModalSpec modal_spec;
  bool loop = false;
  std::uint8_t bus = 1;
  VoiceParams p;
  float value = 0;  // Stop/StopAll: fade seconds; SetBus/SetWet/SetMaster: level; SetPaused: 0/1
};

struct Event {
  enum Kind : std::uint8_t { Ended, Stopped };
  Kind kind = Ended;
  std::uint16_t slot = 0;
  std::uint32_t id = 0;
};

class Mixer {
 public:
  explicit Mixer(int slots);
  ~Mixer();
  Mixer(const Mixer&) = delete;
  Mixer& operator=(const Mixer&) = delete;

  int slots() const { return slot_count_; }
  // Game thread side of the rings.
  bool send(const Command& c) { return commands_->push(c); }
  bool receive(Event& e) { return events_->pop(e); }
  unsigned pending_commands() const { return commands_->size(); }

  // Audio thread: `frames` interleaved stereo frames (any count; 10 ms blocks inside).
  void render(float* interleaved, int frames);

  Fdn& reverb() { return reverb_; }
  OutputStage& output() { return output_; }

  // Statistics, readable from any thread.
  float load() const { return load_.load(std::memory_order_relaxed); }  // render time / real time, smoothed
  int active_voices() const { return active_.load(std::memory_order_relaxed); }
  std::uint64_t frames_rendered() const { return frames_.load(std::memory_order_relaxed); }

  struct Voice;

 private:
  void apply(const Command& c);
  void render_block(float* out_l, float* out_r, int frames);
  void mix_voice(Voice& v, float* out_l, float* out_r, int frames);
  void generate(Voice& v, int frames);
  void finish(Voice& v, Event::Kind kind);

  using CommandRing = SpscRing<Command, 2048>;
  using EventRing = SpscRing<Event, 4096>;
  std::unique_ptr<CommandRing> commands_;
  std::unique_ptr<EventRing> events_;
  std::unique_ptr<Voice[]> voices_;
  int slot_count_ = 0;
  std::vector<float> history_;  // slots x kHistory
  std::vector<float> src_l_, src_r_, proc_, send_bus_, block_l_, block_r_;
  std::vector<float> scratch_dl_, scratch_dr_, scratch_gl_, scratch_gr_, scratch_gs_;
  float bus_target_[kBusCount] = {1, 1, 1};
  float wet_ = 1, master_ = 1;
  bool paused_ = false;
  Fdn reverb_;
  OutputStage output_;
  float k_smooth_, k_delay_, k_itd_;
  std::atomic<float> load_{0};
  std::atomic<int> active_{0};
  std::atomic<std::uint64_t> frames_{0};
};

}  // namespace d3::audio
