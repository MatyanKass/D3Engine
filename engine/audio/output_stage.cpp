// Output stage. Ported from D3SoundMC OutputStage.java.
#include "audio/output_stage.h"

#include <algorithm>
#include <cmath>

namespace d3::audio {

OutputStage::OutputStage() {
  release_ = 1.0f - float(std::exp(-1.0 / (0.05 * kRate)));
  std::fill(gain_history_, gain_history_ + kRing, 1.0f);
  configure(nullptr, false);
  pending_ = handoff_.read();
  handoff_.update();
  pending_ = handoff_.read();
}

void OutputStage::configure(const float gains_db[kBands], bool enabled) {
  double target[kBands];
  for (int b = 0; b < kBands; ++b) {
    const float v = gains_db ? gains_db[b] : 0.0f;
    target[b] = enabled && std::isfinite(v) ? std::clamp(v, -12.0f, 12.0f) : 0.0;
  }
  Config& slot = handoff_.write_slot();
  slot.c = decay::design_target(kRate, target);
  // Do not invert deep headphone notches into unbounded boosts.
  const double boost = std::max(0.0, decay::peak_db(slot.c, kRate));
  slot.c[0] *= float(std::pow(10.0, -boost / 20));
  slot.serial = next_serial_++;
  handoff_.publish();
}

void OutputStage::clear() {
  std::fill(delay_l_, delay_l_ + kRing, 0.0f);
  std::fill(delay_r_, delay_r_ + kRing, 0.0f);
  left_.clear();
  right_.clear();
  prev_left_.clear();
  prev_right_.clear();
  write_ = head_ = tail_ = 0;
  frame_ = 0;
  limiter_gain_ = held_gain_ = 1;
  std::fill(gain_history_, gain_history_ + kRing, 1.0f);
  gain_sum_ = kRing;
  gain_write_ = 0;
  transition_remaining_ = 0;
  applied_ = 0;
}

namespace {
float safe_input(float v, float volume) {
  // Invalid PCM must not overflow the recursive calibration state before limiting.
  return std::isfinite(v) ? float(std::clamp(double(v) * volume, -1e6, 1e6)) : 0.0f;
}
}  // namespace

void OutputStage::process(float* out_l, float* out_r, int frames, float master) {
  if (handoff_.update()) pending_ = handoff_.read();
  const float volume = std::isfinite(master) ? std::clamp(master, 0.0f, 5.0f) : 0.0f;
  for (int i = 0; i < frames; ++i, ++frame_) {
    if (pending_.serial != applied_ && transition_remaining_ == 0) {
      prev_left_.copy_from(left_);
      prev_right_.copy_from(right_);
      left_.configure(pending_.c);
      right_.configure(pending_.c);
      transition_remaining_ = applied_ == 0 ? 0 : kTransition;
      applied_ = pending_.serial;
    }
    const float in_l = safe_input(out_l[i], volume), in_r = safe_input(out_r[i], volume);
    float l = left_.process(in_l), r = right_.process(in_r);
    if (transition_remaining_ > 0) {
      const float mix = 1.0f - float(transition_remaining_) / kTransition;
      l = prev_left_.process(in_l) * (1 - mix) + l * mix;
      r = prev_right_.process(in_r) * (1 - mix) + r * mix;
      --transition_remaining_;
    }
    if (!std::isfinite(l)) {
      left_.clear();
      prev_left_.clear();
      l = 0;
    }
    if (!std::isfinite(r)) {
      right_.clear();
      prev_right_.clear();
      r = 0;
    }
    const float peak = std::max(std::fabs(l), std::fabs(r));
    while (head_ != tail_ && peak_index_[head_] < frame_ - kLookahead) head_ = next(head_);
    while (head_ != tail_) {
      const int last = tail_ == 0 ? kRing : tail_ - 1;
      if (peak_value_[last] > peak) break;
      tail_ = last;
    }
    peak_index_[tail_] = frame_;
    peak_value_[tail_] = peak;
    tail_ = next(tail_);
    const float wanted = peak_value_[head_] > kCeiling ? kCeiling / peak_value_[head_] : 1.0f;
    if (wanted < held_gain_) held_gain_ = wanted;
    else held_gain_ += (wanted - held_gain_) * release_;
    // In double: the Java original subtracted in float, so the running sum drifted and
    // the ceiling test saw a 1e-4 overshoot after a 1e4 spike. Resummed once per window.
    gain_sum_ += double(held_gain_) - double(gain_history_[gain_write_]);
    gain_history_[gain_write_] = held_gain_;
    if (++gain_write_ == kRing) {
      gain_write_ = 0;
      double sum = 0;
      for (int k = 0; k < kRing; ++k) sum += gain_history_[k];
      gain_sum_ = sum;
    }
    limiter_gain_ = std::min(1.0f, float(gain_sum_ / kRing));
    delay_l_[write_] = l;
    delay_r_[write_] = r;
    if (++write_ == kRing) write_ = 0;
    out_l[i] = delay_l_[write_] * limiter_gain_;
    out_r[i] = delay_r_[write_] * limiter_gain_;
  }
}

}  // namespace d3::audio
