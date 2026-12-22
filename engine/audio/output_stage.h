// Kinex audio — output stage (ported from D3SoundMC OutputStage.java): optional
// seven-band headphone calibration, then a stereo-linked sample-peak limiter with a
// 1 ms look-ahead. The held gain (window minimum with 50 ms release) is box-averaged
// over the look-ahead, so it reaches each peak's requirement exactly when the peak
// leaves the delay line: the output never exceeds kCeiling and never steps.
#pragma once

#include "audio/dsp.h"

namespace d3::audio {

class OutputStage {
 public:
  static constexpr int kLookahead = kRate / 1000;
  static constexpr float kCeiling = 0.95f;

  OutputStage();
  // Game thread: dB per octave (+-12), enabled = false is neutral.
  void configure(const float gains_db[kBands], bool enabled);
  // Audio thread: in-place, master volume 0..5 applied before limiting.
  void process(float* left, float* right, int frames, float master);
  void clear();
  float limiter_gain() const { return limiter_gain_; }

 private:
  struct Config {
    ShelfCoeffs c{};
    std::uint64_t serial = 0;
  };
  static constexpr int kRing = kLookahead + 1;
  static constexpr int kTransition = kRate / 50;
  int next(int at) const { return ++at == kRing + 1 ? 0 : at; }

  float delay_l_[kRing]{}, delay_r_[kRing]{};
  long long peak_index_[kRing + 1]{};
  float peak_value_[kRing + 1]{};
  int write_ = 0, head_ = 0, tail_ = 0;
  long long frame_ = 0;
  float held_gain_ = 1, limiter_gain_ = 1;
  float gain_history_[kRing]{};
  double gain_sum_ = kRing;
  int gain_write_ = 0;
  float release_;
  DecayFilter left_, right_, prev_left_, prev_right_;
  TripleBuffer<Config> handoff_;
  Config pending_;
  std::uint64_t applied_ = 0;
  int transition_remaining_ = 0;
  std::uint64_t next_serial_ = 1;
};

}  // namespace d3::audio
