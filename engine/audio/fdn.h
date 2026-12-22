// Kinex audio — room tail: eight-line Hadamard FDN with passive octave-fitted decay
// filters (ported from D3SoundMC Fdn.java).
//
// Energy calibration: with a unitary feedback matrix the input is equalised to
// k_b = sqrt(sum_i(1 - g_i(f_b)^2)) per octave, and the plain two-ear decode sums
// +-1/2 per line, so each ear gets unit energy per unit send energy in every band:
// the tail level is set by the sends alone, RT60 only shapes it.
//
// configure()/design() run on the game thread; the finished immutable design is handed
// to process() (audio thread) through a triple buffer, then crossfaded over 20 ms.
// The mod's directional LateField/HRIR decode is not ported (2D: plain stereo decode).
#pragma once

#include <cstdint>
#include <vector>

#include "audio/dsp.h"

namespace d3::audio {

struct FdnConfig {
  float rt60[kBands]{};
  int lengths[8]{};
  ShelfCoeffs coefficients[8]{};
  EqTarget input;
  float input_gains[kBands]{};
  std::uint64_t serial = 0;
};

class Fdn {
 public:
  static constexpr int N = 8;
  explicit Fdn(int sample_rate = kRate);

  // Game thread: a complete design for octave decay times (s) and the mean free path (m).
  FdnConfig design(const float rt60[kBands], float mean_free_path, float speed_of_sound) const;
  // Game thread: hand a design to the audio thread.
  void publish(const FdnConfig& c);
  void configure(const float rt60[kBands], float mean_free_path, float speed_of_sound) {
    publish(design(rt60, mean_free_path, speed_of_sound));
  }

  // Audio thread. Adds the tail of `input` (mono send) to outL/outR. wet: 0..2 user trim.
  void process(const float* input, float* out_l, float* out_r, int frames, float wet);
  // Audio thread: silence the tail (stop-all, device change).
  void clear();

  // Diagnostics of the newest published design (game thread).
  int delay_samples(int line) const { return last_.lengths[line] + loop_len_[line]; }
  double feedback_gain(int line, float frequency) const;
  float input_gain(int band) const { return last_.input_gains[band]; }

 private:
  void begin(const FdnConfig& c);
  static void hadamard(float* x);

  int rate_;
  std::vector<float> lines_[N];
  int write_pos_[N]{}, lengths_[N]{}, prev_lengths_[N]{};
  DecayFilter filters_[N], prev_filters_[N];
  int transition_remaining_ = 0, transition_frames_;
  float wet_smoothing_, wet_now_ = 0;
  bool wet_primed_ = false;
  float v_[N]{};
  std::vector<float> ap_buf_[4];
  int ap_pos_[4]{}, ap_len_[4]{};
  std::vector<float> loop_buf_[N];
  int loop_pos_[N]{}, loop_len_[N]{};
  EqState input_eq_;
  float input_level_ = 0;
  bool input_primed_ = false;

  TripleBuffer<FdnConfig> handoff_;
  FdnConfig pending_;           // audio thread: newest received
  std::uint64_t applied_ = 0;   // serial of the design in use (0 = none)
  float applied_level_ = 1.0f;
  FdnConfig last_;              // game thread: newest published
  std::uint64_t next_serial_ = 1;
};

}  // namespace d3::audio
