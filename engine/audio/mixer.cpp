// Audio-thread core. Ported from D3SoundMC Mixer.java / Source.java (2D adaptation:
// one direct path per voice, no HRIR; see mixer.h).
#include "audio/mixer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <span>

#include "audio/clip.h"

#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#include <xmmintrin.h>
#define KINEX_AUDIO_SSE 1
#endif

namespace d3::audio {

namespace {
constexpr float kQuiet = 1e-6f;
constexpr int kHistory = 16384;  // per voice: 0.34 s of propagation delay (~117 m)
constexpr std::uint64_t kHistMask = kHistory - 1;
constexpr int kMirror = 16;  // the first frames repeated after the end: FIR reads never wrap
constexpr std::size_t kHistStride = kHistory + kMirror;
constexpr float kItdSlew = 0.02f;  // largest ITD change per ear, samples per sample
constexpr float kMaxDelaySamples = float(kHistory - kBlock - 16);  // a block of write-ahead

struct DelayState {
  float input = 0, output = 0;
};

// Delay in samples, finite and inside the history (Source.safeDelay).
float safe_delay(float seconds) {
  if (!std::isfinite(seconds)) return 0.0f;
  const float frames = std::clamp(seconds * kRate, 0.0f, kMaxDelaySamples);
  const float nearest = std::round(frames);
  return std::fabs(frames - nearest) < 1e-4f ? nearest : frames;
}

float finite_or(float v, float fallback) { return std::isfinite(v) ? v : fallback; }

}  // namespace

struct Mixer::Voice {
  bool active = false;
  bool unreported = false;  // finished, but the event ring was full
  Event::Kind end_kind = Event::Ended;
  std::uint32_t id = 0;
  std::uint16_t slot = 0;
  const Clip* clip = nullptr;
  Stream* stream = nullptr;
  bool modal = false;
  ModalSpec ms;
  double ph_re[kModes]{}, ph_im[kModes]{}, rot_re[kModes]{}, rot_im[kModes]{};
  std::uint64_t modal_frames = 0;
  bool loop = false;
  std::uint8_t bus = 1;
  VoiceParams p;
  double cursor = 0;
  bool stopping = false;
  float stop_gain = 1, stop_step = 0;
  float gl = 0, gr = 0, gs = 0;
  // Delay smoothers in double: in float a 60 ms glide stalls up to 0.35 samples short of
  // its target (the step drops under half an ulp), so a voice would never settle.
  double delay_mean = 0, itd_half = 0, itd_stage = 0;
  float dl = 0, dr = 0;
  EqState eq;
  AirShelfState shelf;
  float* hist = nullptr;
  std::uint64_t out_frames = 0;
  DelayState fl, fr;
  std::int64_t ended_at = -1;  // output frame at which the source ran out
  bool quiet = false;
  bool emitted_any = false;

  void set_delays(float l, float r) {
    dl = l;
    dr = r;
    delay_mean = (double(l) + r) * 0.5;
    itd_half = itd_stage = (double(l) - r) * 0.5;
  }
  // One sample of both delay smoothers toward a pair of ear delays (Source.Voice.trackDelays).
  void track_delays(float l, float r, float k_delay, float k_itd) {
    delay_mean += ((double(l) + r) * 0.5 - delay_mean) * k_delay;
    itd_stage += ((double(l) - r) * 0.5 - itd_stage) * k_itd;
    itd_half += std::clamp((itd_stage - itd_half) * k_itd, double(-kItdSlew), double(kItdSlew));
    dl = float(std::max(0.0, delay_mean + itd_half));
    dr = float(std::max(0.0, delay_mean - itd_half));
  }
};

namespace {

// Fractional read of the history at `delay` samples before frame f (Source.history).
// Integer arithmetic only (no floor/double conversions in the hot loop).
KINEX_AUDIO_INLINE float hist_read(const float* buf, std::int64_t f, float delay, DelayState& st, const float* frac) {
  if (!(delay < float(kHistory - 2))) return 0.0f;
  const std::int64_t di = std::int64_t(delay);  // delay >= 0: truncation = floor
  const float fd = delay - float(di);
  if (fd < 1e-7f) {  // integer delay
    if (di > f) return 0.0f;
    const float v = buf[std::uint64_t(f - di) & kHistMask];
    st.input = st.output = v;
    return v;
  }
  // position f - delay = base + fraction with base = f - di - 1, fraction = 1 - fd.
  const std::int64_t base = f - di - 1;
  if (base < 0) return 0.0f;  // emitted before the voice started
  const float fraction = 1.0f - fd;
  if (fraction < 1e-7f) {
    const float v = buf[std::uint64_t(base) & kHistMask];
    st.input = st.output = v;
    return v;
  }
  if (delay < 6) {
    // A centred sinc cannot read not-yet-emitted frames at tiny delays: causal Thiran section.
    const float x = buf[std::uint64_t(base + 1) & kHistMask];
    const float d = 1 - fraction, a = (1 - d) / (1 + d);
    const float y = a * x + st.input - a * st.output;
    st.input = x;
    st.output = y;
    return y;
  }
  const int phase = std::min(int(fraction * sinc::kFracPhases), sinc::kFracPhases - 1);
  const float* k = frac + std::size_t(phase) * sinc::kFracTaps;
  const std::int64_t first = base - 5;
  float result;
  if (first >= 0) {  // with delay >= 6 every tap is emitted; the mirror keeps it contiguous
    result = dot4n(buf + (std::uint64_t(first) & kHistMask), k, sinc::kFracTaps);
  } else {
    result = 0;
    for (int t = 0; t < sinc::kFracTaps; ++t) {
      const std::int64_t s = first + t;
      if (s >= 0) result += buf[std::uint64_t(s) & kHistMask] * k[t];
    }
  }
  st.input = buf[std::uint64_t(base + 1) & kHistMask];
  st.output = result;
  return result;
}

// A block of hist_read at one fixed delay (frames f0 .. f0 + frames - 1): the same
// numbers, with the kernel chosen once and run over a contiguous span.
inline void read_block(const float* buf, std::int64_t f0, float delay, DelayState& st, const float* frac, float* y,
                       int frames) {
  const std::int64_t di = std::int64_t(delay);
  const float fd = delay - float(di);
  const std::int64_t first0 = f0 - di - 1 - 5;
  const bool simple = delay >= 6 && fd >= 1e-7f && 1.0f - fd >= 1e-7f && first0 >= 0 &&
                      (std::uint64_t(first0) & kHistMask) + std::uint64_t(frames) + 12 <= kHistStride;
  if (!simple) {
    for (int n = 0; n < frames; ++n) y[n] = hist_read(buf, f0 + n, delay, st, frac);
    return;
  }
  const float fraction = 1.0f - fd;
  const int phase = std::min(int(fraction * sinc::kFracPhases), sinc::kFracPhases - 1);
  const float* h = buf + (std::uint64_t(first0) & kHistMask);
  fir12_block(h, frac + std::size_t(phase) * sinc::kFracTaps, y, frames);
  st.input = buf[std::uint64_t(f0 + frames - 1 - di) & kHistMask];
  st.output = y[frames - 1];
}

// Windowed-sinc read of a clip channel at fractional index (Source.sample).
KINEX_AUDIO_INLINE float clip_sample(const float* ch, std::size_t len, double index, bool loop, const float* bank) {
  std::int64_t base = std::int64_t(index);  // index >= 0
  const double fl = double(base);
  // Nearest kernel phase (half the error of truncation); phase kPhases = phase 0 of the next sample.
  int phase = int((index - fl) * sinc::kPhases + 0.5);
  if (phase >= sinc::kPhases) {
    phase = 0;
    ++base;
  }
  const float* k = bank + std::size_t(phase) * sinc::kTaps;
  const std::int64_t first = base - sinc::kLeft;
  const std::int64_t n = std::int64_t(len);
  if (first >= 0 && first + sinc::kTaps <= n) return dot4n(ch + first, k, sinc::kTaps);
  float v = 0;
  for (int t = 0; t < sinc::kTaps; ++t) {
    std::int64_t s = first + t;
    if (loop) {
      s %= n;
      if (s < 0) s += n;
    } else if (s < 0 || s >= n) {
      continue;
    }
    v += ch[s] * k[t];
  }
  return v;
}

}  // namespace

Mixer::Mixer(int slots)
    : commands_(std::make_unique<CommandRing>()),
      events_(std::make_unique<EventRing>()),
      voices_(std::make_unique<Voice[]>(std::size_t(slots))),
      slot_count_(slots) {
  sinc::init();
  history_.assign(std::size_t(slots) * kHistStride, 0.0f);
  for (int i = 0; i < slots; ++i) {
    voices_[std::size_t(i)].hist = history_.data() + std::size_t(i) * kHistStride;
    voices_[std::size_t(i)].slot = std::uint16_t(i);
  }
  for (auto* b : {&src_l_, &src_r_, &proc_, &send_bus_, &block_l_, &block_r_, &scratch_dl_, &scratch_dr_,
                  &scratch_gl_, &scratch_gr_, &scratch_gs_})
    b->assign(kBlock, 0.0f);
  k_smooth_ = 1.0f - float(std::exp(-1.0 / (0.004 * kRate)));
  k_delay_ = 1.0f - float(std::exp(-1.0 / (0.060 * kRate)));
  k_itd_ = 1.0f - float(std::exp(-1.0 / (0.003 * kRate)));
}

Mixer::~Mixer() = default;

void Mixer::apply(const Command& c) {
  switch (c.kind) {
    case Command::Play: {
      if (c.slot >= slot_count_) return;
      Voice& v = voices_[c.slot];
      if (v.active) finish(v, Event::Stopped);  // the game thread never does this; be safe
      v.active = true;
      v.unreported = false;
      v.id = c.id;
      v.clip = c.clip;
      v.stream = c.stream;
      v.modal = c.modal;
      v.loop = c.loop;
      v.bus = std::min<std::uint8_t>(c.bus, kBusCount - 1);
      v.p = c.p;
      v.cursor = 0;
      v.stopping = false;
      v.stop_gain = 1;
      v.gl = v.gr = v.gs = 0;
      v.out_frames = 0;
      v.ended_at = -1;
      v.fl = v.fr = DelayState{};
      v.eq.clear();
      v.eq.configure(v.p.eq);
      v.eq.clear_memory();
      v.shelf.clear();
      v.quiet = false;
      v.emitted_any = false;
      std::memset(v.hist, 0, sizeof(float) * kHistStride);
      v.set_delays(safe_delay(v.p.delay_l), safe_delay(v.p.delay_r));
      if (v.modal) {
        v.ms = c.modal_spec;
        double longest = 0;
        for (int m = 0; m < kModes; ++m) {
          const double w = 2 * 3.14159265358979 * std::clamp(double(v.ms.freq[m]), 0.0, 0.45 * kRate) / kRate;
          const double r = std::exp(-std::max(0.0, double(v.ms.decay[m])) / kRate);
          v.rot_re[m] = r * std::cos(w);
          v.rot_im[m] = r * std::sin(w);
          v.ph_re[m] = finite_or(v.ms.gain[m], 0.0f);
          v.ph_im[m] = 0;
          if (v.ms.gain[m] > kQuiet && v.ms.decay[m] > 0)
            longest = std::max(longest, double(std::log(v.ms.gain[m] / kQuiet) / v.ms.decay[m]));
        }
        v.modal_frames = std::uint64_t(std::min(longest, 10.0) * kRate) + 1;
      }
      active_.fetch_add(1, std::memory_order_relaxed);
      break;
    }
    case Command::Update: {
      if (c.slot >= slot_count_) return;
      Voice& v = voices_[c.slot];
      if (!v.active || v.id != c.id) return;
      v.p = c.p;
      v.eq.configure(v.p.eq);
      if (c.bus < kBusCount) v.bus = c.bus;
      break;
    }
    case Command::Stop: {
      if (c.slot >= slot_count_) return;
      Voice& v = voices_[c.slot];
      if (!v.active || v.id != c.id) return;
      v.stopping = true;
      v.stop_step = 1.0f / std::max(64.0f, finite_or(c.value, 0.0f) * kRate);
      break;
    }
    case Command::StopAll:
      for (Voice& v : std::span<Voice>(voices_.get(), std::size_t(slot_count_)))
        if (v.active) {
          v.stopping = true;
          v.stop_step = 1.0f / std::max(64.0f, finite_or(c.value, 0.0f) * kRate);
        }
      break;
    case Command::SetBus:
      if (c.bus < kBusCount) bus_target_[c.bus] = std::clamp(finite_or(c.value, 0.0f), 0.0f, 4.0f);
      break;
    case Command::SetPaused: paused_ = c.value != 0; break;
    case Command::SetWet: wet_ = std::clamp(finite_or(c.value, 1.0f), 0.0f, 2.0f); break;
    case Command::SetMaster: master_ = std::clamp(finite_or(c.value, 1.0f), 0.0f, 4.0f); break;
  }
}

void Mixer::finish(Voice& v, Event::Kind kind) {
  v.active = false;
  v.clip = nullptr;
  v.stream = nullptr;
  active_.fetch_sub(1, std::memory_order_relaxed);
  Event e;
  e.kind = kind;
  e.slot = v.slot;
  e.id = v.id;
  if (!events_->push(e)) {
    v.unreported = true;
    v.end_kind = kind;
  }
}

namespace {
// Denormals off on the audio thread (flush-to-zero, denormals-are-zero), restored after:
// a decaying filter must not drop into the slow subnormal range (D3 Sound flushes
// below 1e-20 by hand for the same reason; this also covers the smoothers).
struct DenormalGuard {
#ifdef KINEX_AUDIO_SSE
  unsigned saved = _mm_getcsr();
  DenormalGuard() { _mm_setcsr(saved | 0x8040u); }
  ~DenormalGuard() { _mm_setcsr(saved); }
#elif defined(__aarch64__)
  std::uint64_t saved = 0;
  DenormalGuard() {
    asm volatile("mrs %0, fpcr" : "=r"(saved));
    asm volatile("msr fpcr, %0" ::"r"(saved | (std::uint64_t(1) << 24)));
  }
  ~DenormalGuard() { asm volatile("msr fpcr, %0" ::"r"(saved)); }
#endif
};
}  // namespace

void Mixer::render(float* out, int frames) {
  const DenormalGuard ftz;
  using clk = std::chrono::steady_clock;
  int done = 0;
  while (done < frames) {
    const int n = std::min(kBlock, frames - done);
    const auto t0 = clk::now();
    render_block(block_l_.data(), block_r_.data(), n);
    const double sec = std::chrono::duration<double>(clk::now() - t0).count();
    const float load = float(sec * kRate / n);
    load_.store(load_.load(std::memory_order_relaxed) + (load - load_.load(std::memory_order_relaxed)) * 0.08f,
                std::memory_order_relaxed);
    for (int i = 0; i < n; ++i) {
      out[(done + i) * 2] = block_l_[std::size_t(i)];
      out[(done + i) * 2 + 1] = block_r_[std::size_t(i)];
    }
    done += n;
  }
  frames_.fetch_add(std::uint64_t(frames), std::memory_order_relaxed);
}

void Mixer::render_block(float* out_l, float* out_r, int frames) {
  Command c;
  for (int guard = 0; guard < 4096 && commands_->pop(c); ++guard) apply(c);
  for (Voice& v : std::span<Voice>(voices_.get(), std::size_t(slot_count_)))
    if (v.unreported) {
      Event e;
      e.kind = v.end_kind;
      e.slot = v.slot;
      e.id = v.id;
      if (events_->push(e)) v.unreported = false;
    }
  std::fill(out_l, out_l + frames, 0.0f);
  std::fill(out_r, out_r + frames, 0.0f);
  std::fill(send_bus_.begin(), send_bus_.begin() + frames, 0.0f);
  if (paused_) return;
  for (Voice& v : std::span<Voice>(voices_.get(), std::size_t(slot_count_)))
    if (v.active) mix_voice(v, out_l, out_r, frames);
  reverb_.process(send_bus_.data(), out_l, out_r, frames, wet_);
  output_.process(out_l, out_r, frames, master_);
}

// Source samples of this block into src_l_/src_r_ (src_r_ only for stereo
// non-spatial clips/streams); advances the cursor; records the end.
void Mixer::generate(Voice& v, int frames) {
  float* L = src_l_.data();
  float* R = src_r_.data();
  const bool want_stereo = !v.p.spatial;
  const double rate = std::clamp(double(finite_or(v.p.pitch, 1.0f)), 0.05, 8.0);
  if (v.modal) {
    for (int n = 0; n < frames; ++n) {
      float s = 0;
      if (v.cursor < double(v.modal_frames)) {
        for (int m = 0; m < kModes; ++m) {
          const double re = v.ph_re[m] * v.rot_re[m] - v.ph_im[m] * v.rot_im[m];
          const double im = v.ph_re[m] * v.rot_im[m] + v.ph_im[m] * v.rot_re[m];
          v.ph_re[m] = re;
          v.ph_im[m] = im;
          s += float(im);
        }
        v.cursor += 1;
      } else if (v.ended_at < 0) {
        v.ended_at = std::int64_t(v.out_frames) + n;
      }
      L[n] = R[n] = s;
    }
    return;
  }
  if (v.stream) {
    Stream& st = *v.stream;
    const std::uint64_t written = st.written();
    const bool complete = st.complete();
    const float* ring = st.ring();
    const float* bank = sinc::bank(rate);
    const std::uint64_t cap = Stream::kCapacity;
    for (int n = 0; n < frames; ++n) {
      const bool available = v.cursor < double(written) &&
                             (complete || (rate == 1.0 && v.cursor == double(std::int64_t(v.cursor))) ||
                              v.cursor + sinc::kTaps / 2 < double(written));
      if (!available) {
        L[n] = R[n] = 0;
        if (complete && v.cursor >= double(written) && v.ended_at < 0) v.ended_at = std::int64_t(v.out_frames) + n;
        continue;
      }
      const double fl = double(std::int64_t(v.cursor));
      if (rate == 1.0 && v.cursor == fl) {
        const std::size_t at = std::size_t(std::uint64_t(fl) % cap) * 2;
        L[n] = ring[at];
        R[n] = ring[at + 1];
      } else {
        const std::int64_t base = std::int64_t(fl);
        const float* k = bank + std::size_t(std::clamp(int((v.cursor - fl) * sinc::kPhases), 0, sinc::kPhases - 1)) *
                                    sinc::kTaps;
        const std::int64_t oldest = written > cap ? std::int64_t(written - cap) : 0;
        float a = 0, b = 0;
        for (int t = 0; t < sinc::kTaps; ++t) {
          const std::int64_t s = base - sinc::kLeft + t;
          if (s < oldest || s >= std::int64_t(written)) continue;
          const std::size_t at = std::size_t(std::uint64_t(s) % cap) * 2;
          a += ring[at] * k[t];
          b += ring[at + 1] * k[t];
        }
        L[n] = a;
        R[n] = b;
      }
      v.cursor += rate;
    }
    const double keep = double(std::int64_t(v.cursor)) - sinc::kTaps;
    st.set_consumed(keep > 0 ? std::uint64_t(keep) : 0);
    if (want_stereo) return;
    for (int n = 0; n < frames; ++n) L[n] = (L[n] + R[n]) * 0.5f;
    return;
  }
  const Clip* clip = v.clip;
  if (!clip || clip->frames == 0) {
    std::fill(L, L + frames, 0.0f);
    std::fill(R, R + frames, 0.0f);
    if (v.ended_at < 0) v.ended_at = std::int64_t(v.out_frames);
    return;
  }
  const std::size_t len = clip->frames;
  const float* cl = clip->left.data();
  const float* cr = clip->stereo ? clip->right.data() : cl;
  const float* bank = sinc::bank(rate);
  for (int n = 0; n < frames; ++n) {
    if (!v.loop && v.cursor >= double(len)) {
      L[n] = R[n] = 0;
      if (v.ended_at < 0) v.ended_at = std::int64_t(v.out_frames) + n;
      continue;
    }
    const double fl = double(std::int64_t(v.cursor));
    if (rate == 1.0 && v.cursor == fl) {
      // Integer cursor at pitch 1: copy straight through to the end of this run.
      std::size_t at = std::size_t(fl);
      int run = int(std::min<std::size_t>(std::size_t(frames - n), len - at));
      for (int i = 0; i < run; ++i) {
        L[n + i] = cl[at + std::size_t(i)];
        R[n + i] = cr[at + std::size_t(i)];
      }
      n += run - 1;
      v.cursor += run;
      if (v.loop && v.cursor >= double(len)) v.cursor -= double(len);
      continue;
    }
    L[n] = clip_sample(cl, len, v.cursor, v.loop, bank);
    R[n] = clip->stereo ? clip_sample(cr, len, v.cursor, v.loop, bank) : L[n];
    v.cursor += rate;
    if (v.loop && v.cursor >= double(len)) v.cursor = std::fmod(v.cursor, double(len));
  }
  if (!want_stereo && clip->stereo)
    for (int n = 0; n < frames; ++n) L[n] = (L[n] + R[n]) * 0.5f;
}

void Mixer::mix_voice(Voice& v, float* out_l, float* out_r, int frames) {
  const VoiceParams& p = v.p;
  const float bus = bus_target_[v.bus];
  const float tl = std::max(0.0f, finite_or(p.gain_l, 0.0f)) * bus;
  const float tr = std::max(0.0f, finite_or(p.gain_r, 0.0f)) * bus;
  const float ts = std::max(0.0f, finite_or(p.send, 0.0f)) * bus;
  const float ks = k_smooth_;

  // A voice nobody can hear keeps its time line but costs nothing (virtual voice).
  if (tl < kQuiet && tr < kQuiet && ts < kQuiet && v.gl < kQuiet && v.gr < kQuiet && v.gs < kQuiet) {
    v.gl = v.gr = v.gs = 0;
    if (!v.quiet) {
      v.quiet = true;
      v.eq.clear_memory();
      v.shelf.clear();
      v.fl = v.fr = DelayState{};
    }
    // Advance the source exactly as if it were heard (streams must keep being consumed).
    generate(v, frames);
    if (v.stopping) {
      v.stop_gain -= v.stop_step * float(frames);
      if (v.stop_gain <= 0) {
        v.out_frames += std::uint64_t(frames);
        finish(v, Event::Stopped);
        return;
      }
    }
    v.out_frames += std::uint64_t(frames);
    if (v.ended_at >= 0) finish(v, Event::Ended);
    return;
  }
  if (v.quiet) {
    // Waking: old history is stale; start clean at the current delays.
    v.quiet = false;
    std::memset(v.hist, 0, sizeof(float) * kHistStride);
    v.set_delays(safe_delay(p.delay_l), safe_delay(p.delay_r));
  }

  generate(v, frames);
  float* L = src_l_.data();
  float* R = src_r_.data();
  float* send = send_bus_.data();
  bool stopped = false;

  if (p.spatial) {
    // Air absorption shape and the air shelf at emission (both ears share it in 2D).
    float* x = proc_.data();
    const float* shelf = p.shelf_on ? p.shelf : nullptr;
    std::copy(L, L + frames, x);
    SectionRef sections[kSections + air_shelf::kSections];
    int count = 0;
    double gain = 1.0;
    if (v.eq.gather(sections, count, gain)) {
      count += v.shelf.gather(sections + count, shelf);
      cascade_block(x, frames, gain, sections, count);
      v.eq.settle(x, frames);
      v.shelf.settle();
    } else {  // a shape crossfade is running: the per-sample path
      for (int n = 0; n < frames; ++n) x[n] = v.shelf.process(v.eq.process(x[n], ks), shelf);
    }
    const float* frac = sinc::fractional();
    const float tdl = safe_delay(p.delay_l), tdr = safe_delay(p.delay_r);
    // 1) the block into the history (reads never look past the current frame, and the
    //    ring keeps a block more than the longest delay, so writing ahead is safe);
    std::uint64_t f = v.out_frames;
    for (int n = 0; n < frames; ++n, ++f) {
      const std::uint64_t w = f & kHistMask;
      v.hist[w] = x[n];
      if (w < std::uint64_t(kMirror)) v.hist[kHistory + w] = x[n];
    }
    // 2) the smoothers. A settled voice (no stop, gains within -120 dB and delays within
    //    1e-4 sample of their targets) snaps to them and skips the per-sample chains;
    // (A float one-pole stalls about 1e-5 short of its target: 1e-4 is the "settled" bar.)
    const auto near = [](float a, float t) { return std::fabs(a - t) <= 1e-4f * std::fabs(t) + 1e-9f; };
    const bool gains_settled = !v.stopping && near(v.gl, tl) && near(v.gr, tr) && near(v.gs, ts);
    const bool delays_settled = std::fabs(v.delay_mean - (double(tdl) + tdr) * 0.5) < 1e-4 &&
                                std::fabs(v.itd_stage - (double(tdl) - tdr) * 0.5) < 1e-5 &&
                                std::fabs(v.itd_half - v.itd_stage) < 1e-5;
    if (gains_settled && delays_settled) {
      v.gl = tl;
      v.gr = tr;
      v.gs = ts;
      v.set_delays(std::max(0.0f, tdl), std::max(0.0f, tdr));
      // 3a) fixed delays: one kernel per ear over the block.
      float* yl = scratch_dl_.data();
      float* yr = scratch_dr_.data();
      read_block(v.hist, std::int64_t(v.out_frames), v.dl, v.fl, frac, yl, frames);
      read_block(v.hist, std::int64_t(v.out_frames), v.dr, v.fr, frac, yr, frames);
      const float gsh = v.gs * 0.5f;
      for (int n = 0; n < frames; ++n) {
        out_l[n] += yl[n] * v.gl;
        out_r[n] += yr[n] * v.gr;
        send[n] += (yl[n] + yr[n]) * gsh;
      }
    } else {
      float* dl = scratch_dl_.data();
      float* dr = scratch_dr_.data();
      float* gl = scratch_gl_.data();
      float* gr = scratch_gr_.data();
      float* gs = scratch_gs_.data();
      for (int n = 0; n < frames; ++n) {
        v.track_delays(tdl, tdr, k_delay_, k_itd_);
        float stop = 1.0f;
        if (v.stopping) {
          v.stop_gain = std::max(0.0f, v.stop_gain - v.stop_step);
          stop = v.stop_gain;
        }
        v.gl += (tl * stop - v.gl) * ks;
        v.gr += (tr * stop - v.gr) * ks;
        v.gs += (ts * stop - v.gs) * ks;
        dl[n] = v.dl;
        dr[n] = v.dr;
        gl[n] = v.gl;
        gr[n] = v.gr;
        gs[n] = v.gs * 0.5f;
      }
      // 3b) moving voice: per-ear fractional reads, sample by sample.
      f = v.out_frames;
      for (int n = 0; n < frames; ++n, ++f) {
        const float sl = hist_read(v.hist, std::int64_t(f), dl[n], v.fl, frac);
        const float sr = hist_read(v.hist, std::int64_t(f), dr[n], v.fr, frac);
        out_l[n] += sl * gl[n];
        out_r[n] += sr * gr[n];
        send[n] += (sl + sr) * gs[n];
      }
    }
  } else {
    for (int n = 0; n < frames; ++n) {
      float stop = 1.0f;
      if (v.stopping) {
        v.stop_gain = std::max(0.0f, v.stop_gain - v.stop_step);
        stop = v.stop_gain;
      }
      v.gl += (tl * stop - v.gl) * ks;
      v.gr += (tr * stop - v.gr) * ks;
      v.gs += (ts * stop - v.gs) * ks;
      out_l[n] += L[n] * v.gl;
      out_r[n] += R[n] * v.gr;
      send[n] += (L[n] + R[n]) * 0.5f * v.gs;
    }
  }
  v.out_frames += std::uint64_t(frames);
  if (v.stopping && v.stop_gain <= 0 && v.gl < kQuiet && v.gr < kQuiet) stopped = true;
  if (stopped) {
    finish(v, Event::Stopped);
    return;
  }
  if (v.ended_at >= 0) {
    // Let the delayed path drain: the longest ear delay plus 50 ms.
    const float tail = p.spatial ? std::max(v.dl, v.dr) + 0.05f * kRate : 0.0f;
    if (double(v.out_frames) - double(v.ended_at) > double(tail)) finish(v, Event::Ended);
  }
}

}  // namespace d3::audio
