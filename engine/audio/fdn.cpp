// Room tail FDN. Ported from D3SoundMC Fdn.java (plain decode path).
#include "audio/fdn.h"

#include <algorithm>
#include <cmath>

namespace d3::audio {

namespace {
constexpr float kRatios[Fdn::N] = {1.0f, 1.21f, 1.47f, 1.73f, 2.03f, 2.29f, 2.61f, 2.93f};
constexpr float kNorm = 0.35355339f;
constexpr float kPlainDecode = 0.5f;  // four lines per ear, +-1/2: unit energy
constexpr float kApG = 0.58f;
constexpr float kLoopG = 0.5f;  // lossless allpass in every loop: echo density
constexpr int kLoopAp[Fdn::N] = {67, 89, 113, 131, 157, 173, 197, 223};
constexpr int kApBase[4] = {142, 379, 107, 277};

bool is_prime(int n) {
  if (n < 2) return false;
  for (int d = 2; d * d <= n; ++d)
    if (n % d == 0) return false;
  return true;
}
}  // namespace

Fdn::Fdn(int sample_rate) : rate_(sample_rate) {
  transition_frames_ = std::max(1, rate_ / 50);
  wet_smoothing_ = 1.0f - float(std::exp(-1.0 / (0.02 * rate_)));
  for (int i = 0; i < N; ++i) {
    lines_[i].assign(std::size_t(std::lround(rate_ * 0.4f)), 0.0f);
    lengths_[i] = prev_lengths_[i] = 700 + i * 137;
    loop_len_[i] = std::max(4, int(std::lround(kLoopAp[i] * rate_ / 44100.0f)));
    loop_buf_[i].assign(std::size_t(loop_len_[i]), 0.0f);
  }
  for (int i = 0; i < 4; ++i) {
    ap_len_[i] = std::max(4, int(std::lround(kApBase[i] * rate_ / 44100.0f)));
    ap_buf_[i].assign(std::size_t(ap_len_[i]), 0.0f);
  }
  float initial[kBands];
  std::fill(initial, initial + kBands, 1.0f);
  FdnConfig c = design(initial, 4, 343);
  c.serial = next_serial_++;
  last_ = c;
  handoff_.fill(c);
  pending_ = c;
}

FdnConfig Fdn::design(const float rt60[kBands], float mean_free_path, float speed_of_sound) const {
  FdnConfig c;
  for (int b = 0; b < kBands; ++b) c.rt60[b] = std::isfinite(rt60[b]) ? std::clamp(rt60[b], 0.05f, 12.0f) : 1.0f;
  const float mfp = std::isfinite(mean_free_path) ? mean_free_path : 4.0f;
  const float cs = std::isfinite(speed_of_sound) ? std::max(1.0f, speed_of_sound) : 343.0f;
  float base = std::max(0.004f, mfp / cs) * float(rate_);
  // Short loops with a long tail ring like combs: the loops grow with the longest decay.
  float longest = 0, ratio_sum = 0;
  for (float t : c.rt60) longest = std::max(longest, t);
  for (float r : kRatios) ratio_sum += r;
  base = std::max(base, std::min(0.03f * rate_, std::max(0.012f * rate_, 0.1f * longest * rate_ / ratio_sum)));
  for (int i = 0; i < N; ++i) {
    int length = std::clamp(int(std::lround(base * kRatios[i] + i * 7 + 11)), 32, int(lines_[i].size()) - 8);
    // Mutually prime loops do not share resonances.
    for (;;) {
      bool used = false;
      for (int k = 0; k < i; ++k) used = used || c.lengths[k] == length;
      if (is_prime(length) && !used) break;
      ++length;
    }
    c.lengths[i] = length;
  }
  for (int i = 0; i < N; ++i) c.coefficients[i] = decay::design(rate_, float(c.lengths[i] + loop_len_[i]), c.rt60);
  // k_b = sqrt(sum_i(1 - g_i^2)) at each octave centre: unit output energy per unit input.
  for (int b = 0; b < kBands; ++b) {
    double loss = 0;
    for (int i = 0; i < N; ++i)
      loss += 1 - std::pow(10.0, decay::magnitude_db(c.coefficients[i], kBandHz[b], rate_) / 10);
    c.input_gains[b] = float(std::sqrt(std::max(1e-6, loss)));
  }
  c.input = eq_prepare(c.input_gains);
  return c;
}

void Fdn::publish(const FdnConfig& in) {
  FdnConfig& slot = handoff_.write_slot();
  slot = in;
  slot.serial = next_serial_++;
  last_ = slot;
  handoff_.publish();
}

double Fdn::feedback_gain(int line, float frequency) const {
  return std::pow(10.0, decay::magnitude_db(last_.coefficients[line], frequency, rate_) / 20);
}

void Fdn::clear() {
  for (auto& l : lines_) std::fill(l.begin(), l.end(), 0.0f);
  for (auto& b : ap_buf_) std::fill(b.begin(), b.end(), 0.0f);
  for (auto& b : loop_buf_) std::fill(b.begin(), b.end(), 0.0f);
  for (int i = 0; i < N; ++i) {
    write_pos_[i] = loop_pos_[i] = 0;
    v_[i] = 0;
    filters_[i].clear();
    prev_filters_[i].clear();
  }
  for (int i = 0; i < 4; ++i) ap_pos_[i] = 0;
  transition_remaining_ = 0;
  input_eq_.clear_memory();
}

void Fdn::begin(const FdnConfig& c) {
  const bool first = applied_ == 0;
  transition_remaining_ = first ? 0 : transition_frames_;
  for (int i = 0; i < N; ++i) {
    prev_lengths_[i] = lengths_[i];
    lengths_[i] = c.lengths[i];
    prev_filters_[i].copy_from(filters_[i]);
    filters_[i].configure(c.coefficients[i]);
    if (!first) filters_[i].clear();
  }
  applied_ = c.serial;
  applied_level_ = c.input.level;
  input_eq_.configure(c.input);
  if (!input_primed_) {
    input_eq_.clear_memory();
    input_level_ = c.input.level;
    input_primed_ = true;
  }
}

void Fdn::hadamard(float* x) {
  for (int step = 1; step < N; step <<= 1)
    for (int i = 0; i < N; i += step << 1)
      for (int j = i; j < i + step; ++j) {
        const float a = x[j], b = x[j + step];
        x[j] = a + b;
        x[j + step] = a - b;
      }
  for (int i = 0; i < N; ++i) x[i] *= kNorm;
}

void Fdn::process(const float* input, float* out_l, float* out_r, int frames, float wet) {
  if (handoff_.update()) pending_ = handoff_.read();
  const float target_wet = std::isfinite(wet) ? std::clamp(wet, 0.0f, 2.0f) : 0.0f;
  if (!wet_primed_) {
    wet_now_ = target_wet;
    wet_primed_ = true;
  }
  const float step = 1.0f / float(transition_frames_);
  for (int n = 0; n < frames; ++n) {
    // A newer design waits for the running crossfade.
    if (pending_.serial != applied_ && transition_remaining_ == 0) begin(pending_);
    input_level_ += (applied_level_ - input_level_) * step;
    float sig = input_eq_.process(std::isfinite(input[n]) ? input[n] : 0.0f, step) * input_level_;
    for (int i = 0; i < 4; ++i) {
      float* buf = ap_buf_[i].data();
      const float delayed = buf[ap_pos_[i]];
      const float in = sig - kApG * delayed;
      buf[ap_pos_[i]] = std::fabs(in) < kFlush ? 0.0f : in;
      if (++ap_pos_[i] == ap_len_[i]) ap_pos_[i] = 0;
      sig = delayed + kApG * in;
    }
    const float mix = transition_remaining_ > 0 ? 1.0f - float(transition_remaining_) * step : 1.0f;
    for (int i = 0; i < N; ++i) {
      const int size = int(lines_[i].size());
      int at = write_pos_[i] - lengths_[i];
      if (at < 0) at += size;
      float value = lines_[i][std::size_t(at)];
      if (transition_remaining_ > 0 && prev_lengths_[i] != lengths_[i]) {
        int before = write_pos_[i] - prev_lengths_[i];
        if (before < 0) before += size;
        value = lines_[i][std::size_t(before)] * (1 - mix) + value * mix;
      }
      v_[i] = value;
    }
    wet_now_ += (target_wet - wet_now_) * wet_smoothing_;
    out_l[n] += (v_[0] - v_[1] + v_[2] - v_[3]) * kPlainDecode * wet_now_;
    out_r[n] += (v_[4] - v_[5] + v_[6] - v_[7]) * kPlainDecode * wet_now_;
    hadamard(v_);
    for (int i = 0; i < N; ++i) {
      float feedback = filters_[i].process(v_[i]);
      if (transition_remaining_ > 0) feedback = prev_filters_[i].process(v_[i]) * (1 - mix) + feedback * mix;
      float* ap = loop_buf_[i].data();
      const float delayed = ap[loop_pos_[i]];
      const float into = feedback - kLoopG * delayed;
      ap[loop_pos_[i]] = std::fabs(into) < kFlush ? 0.0f : into;
      if (++loop_pos_[i] == loop_len_[i]) loop_pos_[i] = 0;
      feedback = delayed + kLoopG * into;
      const float next = sig * kNorm + feedback;
      lines_[i][std::size_t(write_pos_[i])] = std::fabs(next) < kFlush || !std::isfinite(next) ? 0.0f : next;
      if (++write_pos_[i] >= int(lines_[i].size())) write_pos_[i] = 0;
    }
    if (transition_remaining_ > 0) --transition_remaining_;
  }
}

}  // namespace d3::audio
