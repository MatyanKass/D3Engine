// Kinex audio (D3 Sound core, ported from D3SoundMC `dev.d3sound.mc.audio`) — DSP
// building blocks shared by the mixer, the room tail and the output stage:
//   * DecayFilter: passive six-shelf IIR fitted to seven octave targets (decay.*);
//   * OctaveEq:    seven octave gains -> cached shelf shape + level, crossfaded state;
//   * Air:         ISO 9613-1 absorption and the speed of sound;
//   * AirShelf:    air-only loss above the 8 kHz band (two RBJ high shelves);
//   * Sinc:        precomputed windowed-sinc banks (pitch/rate) and the 12-tap fractional delay.
//
// Design functions (decay::design, eq_prepare, air_shelf_design) run on the game
// thread; the *State / process() functions run on the audio thread and never allocate.
// Seven bands: 125/250/500/1000/2000/4000/8000 Hz. Energy, not amplitude, adds.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
#include <xmmintrin.h>
#define KINEX_AUDIO_DOT_SSE 1
#elif defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define KINEX_AUDIO_DOT_NEON 1
#endif

#if defined(_MSC_VER)
#define KINEX_AUDIO_INLINE __forceinline
#else
#define KINEX_AUDIO_INLINE inline __attribute__((always_inline))
#endif

namespace d3::audio {

// Dot product of n floats (n a multiple of 4): the FIR kernels of the resampler and
// the fractional delay. SSE on x64, NEON on arm64 (Android), four sums otherwise.
KINEX_AUDIO_INLINE float dot4n(const float* x, const float* k, int n) {
#if defined(KINEX_AUDIO_DOT_SSE)
  __m128 a = _mm_setzero_ps(), b = _mm_setzero_ps();
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    a = _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps(x + i), _mm_loadu_ps(k + i)));
    b = _mm_add_ps(b, _mm_mul_ps(_mm_loadu_ps(x + i + 4), _mm_loadu_ps(k + i + 4)));
  }
  if (i < n) a = _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps(x + i), _mm_loadu_ps(k + i)));
  a = _mm_add_ps(a, b);
  __m128 sh = _mm_movehl_ps(a, a);
  a = _mm_add_ps(a, sh);
  sh = _mm_shuffle_ps(a, a, 1);
  return _mm_cvtss_f32(_mm_add_ss(a, sh));
#elif defined(KINEX_AUDIO_DOT_NEON)
  float32x4_t a = vdupq_n_f32(0.0f);
  for (int i = 0; i < n; i += 4) a = vmlaq_f32(a, vld1q_f32(x + i), vld1q_f32(k + i));
  return vaddvq_f32(a);
#else
  float a0 = 0, a1 = 0, a2 = 0, a3 = 0;
  for (int i = 0; i < n; i += 4) {
    a0 += x[i] * k[i];
    a1 += x[i + 1] * k[i + 1];
    a2 += x[i + 2] * k[i + 2];
    a3 += x[i + 3] * k[i + 3];
  }
  return (a0 + a1) + (a2 + a3);
#endif
}

// y[n] = sum_t k[t] * h[n + t], t < 12, n < frames: one fixed fractional-delay kernel
// over a contiguous history span (settled voices), four outputs at a time.
inline void fir12_block(const float* h, const float* k, float* y, int frames) {
  int n = 0;
#if defined(KINEX_AUDIO_DOT_SSE)
  for (; n + 4 <= frames; n += 4) {
    __m128 acc = _mm_setzero_ps();
    for (int t = 0; t < 12; ++t) acc = _mm_add_ps(acc, _mm_mul_ps(_mm_set1_ps(k[t]), _mm_loadu_ps(h + n + t)));
    _mm_storeu_ps(y + n, acc);
  }
#elif defined(KINEX_AUDIO_DOT_NEON)
  for (; n + 4 <= frames; n += 4) {
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (int t = 0; t < 12; ++t) acc = vmlaq_n_f32(acc, vld1q_f32(h + n + t), k[t]);
    vst1q_f32(y + n, acc);
  }
#endif
  for (; n < frames; ++n) {
    float acc = 0;
    for (int t = 0; t < 12; ++t) acc += k[t] * h[n + t];
    y[n] = acc;
  }
}

inline constexpr int kRate = 48000;           // output and internal clip rate, Hz
inline constexpr int kBlock = 480;            // 10 ms render block
inline constexpr int kBands = 7;
inline constexpr float kBandHz[kBands] = {125, 250, 500, 1000, 2000, 4000, 8000};
// Below this a decaying recursion is inaudible (-400 dB): flushed to zero, no denormal cycles.
inline constexpr float kFlush = 1e-20f;
inline constexpr int kSections = kBands - 1;  // shelves between neighbouring bands
inline constexpr int kShelfCoeffs = 1 + kSections * 5;
using ShelfCoeffs = std::array<float, kShelfCoeffs>;  // {gain, (b0 b1 b2 a1 a2) x 6}

// ---- DecayFilter design (game thread) ------------------------------------------
namespace decay {
// Feedback filter of a delay line of `samples` whose octave decay times are rt60 (s).
ShelfCoeffs design(int rate, float samples, const float rt60[kBands]);
// General octave response fit to dB targets.
ShelfCoeffs design_target(int rate, const double target_db[kBands]);
double peak_db(const ShelfCoeffs& c, int rate);
double magnitude_db(const ShelfCoeffs& c, double frequency, int rate);
}  // namespace decay

// Zero only already inaudible state (near-silence branch).
void flush_state(double* z1, double* z2, int sections);

// One passive six-shelf cascade (transposed direct form II, double state).
class DecayFilter {
 public:
  void configure(const ShelfCoeffs& c) {
    c_ = c;
    has_ = true;
  }
  void clear();
  void copy_from(const DecayFilter& o);
  float process(float input);

 private:
  ShelfCoeffs c_{};
  bool has_ = false;
  double z1_[kSections]{}, z2_[kSections]{};
};

struct SectionRef;

// ---- OctaveEq ------------------------------------------------------------------
// A prepared seven-band target: shape (relative loss, quantized to 1/4 dB) + level
// (the largest band gain). key 0 = identity shape.
struct EqTarget {
  std::uint64_t key = 0;
  ShelfCoeffs c{};
  float level = 1.0f;
  // Sections that do something (bit s): a shelf within 0.01 dB of flat at DC and at
  // Nyquist is skipped. Short game distances leave most low shelves flat.
  std::uint8_t active = 0x3F;
  bool operator==(const EqTarget& o) const { return key == o.key && level == o.level; }
};
// Game thread (internally locked cache of 1024 shapes).
EqTarget eq_prepare(const float gains[kBands]);
// Level at 16 kHz minus level at 8 kHz of the shape, dB (<= 0 when it keeps falling).
float eq_drop_above_8k(const EqTarget& t);

// Audio-thread state: a new shape crossfades from the old one (time given by the
// smoothing coefficient); a shape requested during a fade waits for its end.
class EqState {
 public:
  void configure(const EqTarget& t);
  float process(float input, float smoothing);
  // In place over a block; same result as process() per sample, but section by
  // section with the state in registers when no crossfade is running.
  void process_block(float* x, int n, float smoothing);
  // Fast path for a block without a running crossfade: the active sections and the
  // input gain, to be run by cascade_block (with more sections after them). False
  // while a crossfade runs (then use process()).
  bool gather(SectionRef* out, int& count, double& gain);
  // After cascade_block: clean non-finite results and flush inaudible state.
  void settle(float* x, int n);
  void clear();
  void clear_memory();

 private:
  struct Shape {
    std::uint64_t key = 0;
    ShelfCoeffs c{};
    std::uint8_t active = 0x3F;
  };
  void begin(const Shape& s);
  static float run(float input, const Shape& s, double* z1, double* z2);
  Shape current_, previous_, waiting_;
  bool has_waiting_ = false;
  double z1_[kSections]{}, z2_[kSections]{}, b1_[kSections]{}, b2_[kSections]{};
  float blend_ = 1.0f;
};

// ---- Section cascades over a block ---------------------------------------------
// One biquad section: coefficients {b0 b1 b2 a1 a2} and its two double states.
struct SectionRef {
  const float* c;
  double* z1;
  double* z2;
};
// x[i] = cascade(gain * x[i]) through up to 8 sections, software-pipelined: section s
// works on sample i - s, so the sections' recursions run side by side instead of in one
// long dependency chain (3-4x faster than sample by sample). Same arithmetic as the
// per-sample form (double between sections).
void cascade_block(float* x, int n, double gain, const SectionRef* sections, int count);

// ---- Air (ISO 9613-1) ----------------------------------------------------------
class Air {
 public:
  static constexpr float kHighFrequency = 16000.0f;
  Air(float temperature_c = 20.0f, float humidity_percent = 50.0f, float pressure_kpa = 101.325f);
  float speed_of_sound() const { return speed_; }
  float db_per_meter(int band) const { return db_per_m_[band]; }
  // Amplitude factor of one band over `distance` meters.
  float gain(int band, float distance) const;
  // Extra loss at 16 kHz beyond the 8 kHz band over a path, dB.
  float high_extra_db(float distance) const;
  static double absorption(double f, double temp_c, double humidity, double pressure_kpa);

 private:
  float speed_ = 343.0f;
  float db_per_m_[kBands]{};
  float high_extra_ = 0.0f;
};

// ---- AirShelf ------------------------------------------------------------------
namespace air_shelf {
inline constexpr float kMinDb = 0.05f;
inline constexpr float kMaxDb = 36.0f;
inline constexpr int kSections = 2;
// {b0 b1 b2 a1 a2} of one of two identical sections whose 16-over-8 kHz drop is
// drop_db; false = bypass (drop below kMinDb).
bool design(float drop_db, int rate, float out[5]);
// Amplitude correction per octave band undoing the sections' in-band dip.
void compensation(const float* shelf, int rate, float out[kBands]);
double magnitude_db(const float c[5], double frequency, int rate);
}  // namespace air_shelf

class AirShelfState {
 public:
  float process(float input, const float* c);  // c == nullptr: bypass
  void process_block(float* x, int n, const float* c);
  int gather(SectionRef* out, const float* c);  // sections appended (0 when bypassed)
  void settle();
  void clear();

 private:
  double z1_[air_shelf::kSections]{}, z2_[air_shelf::kSections]{};
};

// ---- Sinc kernels --------------------------------------------------------------
namespace sinc {
inline constexpr int kTaps = 64;
inline constexpr int kPhases = 128;
inline constexpr int kLeft = kTaps / 2 - 1;
inline constexpr int kFracTaps = 12;
inline constexpr int kFracPhases = 256;
// Builds the tables; call once outside the audio thread (AudioEngine does).
void init();
// Kernel bank for input-per-output ratio (anti-aliased when > 1): kPhases x kTaps floats.
const float* bank(double input_per_output);
// Fractional-delay kernel bank: kFracPhases x kFracTaps floats.
const float* fractional();
}  // namespace sinc

// ---- Lock-free handoff ---------------------------------------------------------
// Triple buffer: one writer publishes complete values, one reader takes the newest.
// Neither side blocks or allocates (the mod's immutable snapshots, without a GC).
template <class T>
class TripleBuffer {
 public:
  T& write_slot() { return slots_[back_]; }
  void publish() { back_ = mid_.exchange(back_ | kDirty, std::memory_order_acq_rel) & 3u; }
  // Reader: true when a newer value became current.
  bool update() {
    if (!(mid_.load(std::memory_order_acquire) & kDirty)) return false;
    front_ = mid_.exchange(front_, std::memory_order_acq_rel) & 3u;
    return true;
  }
  const T& read() const { return slots_[front_]; }
  void fill(const T& v) {
    for (T& s : slots_) s = v;
  }

 private:
  static constexpr unsigned kDirty = 4u;
  T slots_[3]{};
  std::atomic<unsigned> mid_{1};
  unsigned back_ = 0, front_ = 2;
};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)  // padded on purpose: head and tail on their own cache lines
#endif
// Single-producer single-consumer ring of trivially copyable values.
template <class T, unsigned N>
class SpscRing {
  static_assert((N & (N - 1)) == 0, "power of two");

 public:
  bool push(const T& v) {
    const unsigned h = head_.load(std::memory_order_relaxed);
    if (h - tail_.load(std::memory_order_acquire) >= N) return false;
    buf_[h & (N - 1)] = v;
    head_.store(h + 1, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {
    const unsigned t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    v = buf_[t & (N - 1)];
    tail_.store(t + 1, std::memory_order_release);
    return true;
  }
  unsigned size() const { return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire); }

 private:
  T buf_[N]{};
  alignas(64) std::atomic<unsigned> head_{0};
  alignas(64) std::atomic<unsigned> tail_{0};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

}  // namespace d3::audio
