// D3 Sound DSP blocks. Ported from D3SoundMC: DecayFilter.java, OctaveEq.java,
// Air.java, AirShelf.java, SincResampler.java (same formulas and constants).
#include "audio/dsp.h"

#if defined(KINEX_AUDIO_DOT_SSE)
#include <emmintrin.h>
#endif

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace d3::audio {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

// ---- DecayFilter ---------------------------------------------------------------

namespace decay {

double magnitude_db(const ShelfCoeffs& c, double frequency, int rate) {
  const double w = 2 * kPi * frequency / rate;
  const double cr = std::cos(w), ci = -std::sin(w), cr2 = std::cos(2 * w), ci2 = -std::sin(2 * w);
  double power = double(c[0]) * c[0];
  for (int s = 0; s < kSections; ++s) {
    const int at = 1 + s * 5;
    const double nr = c[at] + c[at + 1] * cr + c[at + 2] * cr2;
    const double ni = c[at + 1] * ci + c[at + 2] * ci2;
    const double dr = 1 + c[at + 3] * cr + c[at + 4] * cr2;
    const double di = c[at + 3] * ci + c[at + 4] * ci2;
    power *= (nr * nr + ni * ni) / std::max(1e-30, dr * dr + di * di);
  }
  return 10 * std::log10(std::max(1e-30, power));
}

namespace {

ShelfCoeffs coefficients(int rate, const double* p) {
  ShelfCoeffs c{};
  c[0] = float(std::pow(10.0, p[0] / 20));
  for (int s = 0; s < kSections; ++s) {
    const double frequency = std::sqrt(double(kBandHz[s]) * kBandHz[s + 1]);
    const double a = std::pow(10.0, p[s + 1] / 40);
    const double w = 2 * kPi * frequency / rate, cs = std::cos(w);
    const double beta = std::sin(w) * std::sqrt(2 * a);
    const double a0 = (a + 1) - (a - 1) * cs + beta;
    const int at = 1 + s * 5;
    c[at] = float(a * ((a + 1) + (a - 1) * cs + beta) / a0);
    c[at + 1] = float(-2 * a * ((a - 1) + (a + 1) * cs) / a0);
    c[at + 2] = float(a * ((a + 1) + (a - 1) * cs - beta) / a0);
    c[at + 3] = float(2 * ((a - 1) - (a + 1) * cs) / a0);
    c[at + 4] = float(((a + 1) - (a - 1) * cs - beta) / a0);
  }
  return c;
}

bool solve(double m[kBands][kBands + 1]) {
  const int n = kBands;
  for (int p = 0; p < n; ++p) {
    int pivot = p;
    for (int r = p + 1; r < n; ++r)
      if (std::fabs(m[r][p]) > std::fabs(m[pivot][p])) pivot = r;
    if (std::fabs(m[pivot][p]) < 1e-9) return false;
    if (pivot != p)
      for (int j = 0; j <= n; ++j) std::swap(m[p][j], m[pivot][j]);
    const double divisor = m[p][p];
    for (int j = p; j <= n; ++j) m[p][j] /= divisor;
    for (int r = 0; r < n; ++r) {
      if (r == p) continue;
      const double factor = m[r][p];
      for (int j = p; j <= n; ++j) m[r][j] -= factor * m[p][j];
    }
  }
  return true;
}

}  // namespace

ShelfCoeffs design_target(int rate, const double target[kBands]) {
  double params[kBands];
  params[0] = target[0];
  for (int b = 1; b < kBands; ++b) params[b] = target[b] - target[b - 1];
  // Fit the overlapping shelves at the actual octave centres.
  for (int it = 0; it < 6; ++it) {
    const ShelfCoeffs cur = coefficients(rate, params);
    double m[kBands][kBands + 1];
    for (int b = 0; b < kBands; ++b) {
      const double db = magnitude_db(cur, kBandHz[b], rate);
      m[b][kBands] = target[b] - db;
      for (int p = 0; p < kBands; ++p) {
        params[p] += 0.01;
        m[b][p] = (magnitude_db(coefficients(rate, params), kBandHz[b], rate) - db) / 0.01;
        params[p] -= 0.01;
      }
    }
    if (!solve(m)) break;
    for (int p = 0; p < kBands; ++p) params[p] += std::clamp(m[p][kBands], -12.0, 12.0);
  }
  return coefficients(rate, params);
}

double peak_db(const ShelfCoeffs& c, int rate) {
  double peak = -1000;
  for (int i = 0; i <= 512; ++i) peak = std::max(peak, magnitude_db(c, i * rate / 1024.0, rate));
  // Linear spacing alone misses low-frequency peaks between octave bands.
  const double log_range = std::log(rate / 4.0);
  for (int i = 0; i <= 2048; ++i) peak = std::max(peak, magnitude_db(c, 2 * std::exp(log_range * i / 2048.0), rate));
  return peak;
}

ShelfCoeffs design(int rate, float samples, const float rt60[kBands]) {
  double target[kBands];
  for (int b = 0; b < kBands; ++b) target[b] = -60.0 * samples / (double(rate) * rt60[b]);
  ShelfCoeffs r = design_target(rate, target);
  // Every frequency must lose energy, including narrow low-frequency peaks.
  const double pk = peak_db(r, rate);
  if (pk > -0.01) r[0] *= float(std::pow(10.0, (-0.01 - pk) / 20));
  return r;
}

}  // namespace decay

void flush_state(double* z1, double* z2, int sections) {
  for (int s = 0; s < sections; ++s) {
    if (std::fabs(z1[s]) < kFlush) z1[s] = 0;
    if (std::fabs(z2[s]) < kFlush) z2[s] = 0;
  }
}

void DecayFilter::clear() {
  for (int s = 0; s < kSections; ++s) z1_[s] = z2_[s] = 0;
}

void DecayFilter::copy_from(const DecayFilter& o) {
  c_ = o.c_;
  has_ = o.has_;
  for (int s = 0; s < kSections; ++s) {
    z1_[s] = o.z1_[s];
    z2_[s] = o.z2_[s];
  }
}

float DecayFilter::process(float input) {
  if (!has_) return input * 0.7f;
  double v = double(input) * c_[0];
  for (int s = 0; s < kSections; ++s) {
    const int at = 1 + s * 5;
    const double out = c_[at] * v + z1_[s];
    z1_[s] = c_[at + 1] * v - c_[at + 3] * out + z2_[s];
    z2_[s] = c_[at + 2] * v - c_[at + 4] * out;
    v = out;
  }
  if (std::fabs(v) < kFlush) {
    flush_state(z1_, z2_, kSections);
    return 0.0f;
  }
  return std::isfinite(v) ? float(v) : 0.0f;
}

// ---- OctaveEq ------------------------------------------------------------------

namespace {

struct EqCache {
  std::mutex mu;
  std::list<std::uint64_t> lru;  // most recent first
  struct Entry {
    ShelfCoeffs c;
    std::list<std::uint64_t>::iterator pos;
  };
  std::unordered_map<std::uint64_t, Entry> map;
};

EqCache& eq_cache() {
  static EqCache c;
  return c;
}

}  // namespace

namespace {
std::uint8_t active_sections(const ShelfCoeffs& c) {
  std::uint8_t mask = 0;
  for (int s = 0; s < kSections; ++s) {
    const int at = 1 + s * 5;
    const double dc = (double(c[at]) + c[at + 1] + c[at + 2]) / (1.0 + c[at + 3] + c[at + 4]);
    const double ny = (double(c[at]) - c[at + 1] + c[at + 2]) / (1.0 - c[at + 3] + c[at + 4]);
    const double tol = 0.00115;  // 0.01 dB
    if (std::fabs(dc - 1) > tol || std::fabs(ny - 1) > tol || !std::isfinite(dc) || !std::isfinite(ny))
      mask = std::uint8_t(mask | (1u << s));
  }
  return mask;
}
}  // namespace

EqTarget eq_prepare(const float gains[kBands]) {
  float level = 0;
  for (int i = 0; i < kBands; ++i)
    if (std::isfinite(gains[i])) level = std::max(level, std::clamp(gains[i], 0.0f, 8.0f));
  EqTarget t;
  if (level <= 1e-12f) {
    t.level = 0;
    return t;
  }
  std::uint64_t key = 0;
  int loss[kBands];
  for (int i = 0; i < kBands; ++i) {
    const double rel = std::isfinite(gains[i]) ? std::max(1e-6, double(gains[i]) / level) : 1e-6;
    loss[i] = std::clamp(int(std::lround(-80 * std::log10(rel))), 0, 480);
    key |= std::uint64_t(loss[i]) << (i * 9);
  }
  t.level = level;
  t.key = key;
  if (key == 0) return t;
  EqCache& cache = eq_cache();
  std::lock_guard<std::mutex> lock(cache.mu);
  auto it = cache.map.find(key);
  if (it != cache.map.end()) {
    cache.lru.splice(cache.lru.begin(), cache.lru, it->second.pos);
    t.c = it->second.c;
    t.active = active_sections(t.c);
    return t;
  }
  float times[kBands];
  // The shelf fitter targets -60 L / (fs T): an equivalent decay time per quarter dB.
  for (int i = 0; i < kBands; ++i) times[i] = loss[i] == 0 ? INFINITY : 4.0f / float(loss[i]);
  t.c = decay::design(kRate, kRate / 60.0f, times);
  t.active = active_sections(t.c);
  cache.lru.push_front(key);
  cache.map[key] = EqCache::Entry{t.c, cache.lru.begin()};
  if (cache.map.size() > 1024) {
    cache.map.erase(cache.lru.back());
    cache.lru.pop_back();
  }
  return t;
}

float eq_drop_above_8k(const EqTarget& t) {
  if (t.key == 0) return 0;
  return float(decay::magnitude_db(t.c, Air::kHighFrequency, kRate) - decay::magnitude_db(t.c, 8000, kRate));
}

void EqState::configure(const EqTarget& t) {
  if (blend_ < 1) {
    // Restarting now would jump from the blended output back to one shape.
    if (t.key == current_.key) {
      has_waiting_ = false;
    } else {
      waiting_ = Shape{t.key, t.c, t.active};
      has_waiting_ = true;
    }
    return;
  }
  has_waiting_ = false;
  if (current_.key != t.key) begin(Shape{t.key, t.c, t.active});
}

void EqState::begin(const Shape& s) {
  previous_ = current_;
  for (int i = 0; i < kSections; ++i) {
    b1_[i] = z1_[i];
    b2_[i] = z2_[i];
    z1_[i] = z2_[i] = 0;
  }
  current_ = s;
  blend_ = 0;
}

float EqState::run(float input, const Shape& s, double* z1, double* z2) {
  if (s.key == 0) return input;
  const ShelfCoeffs& c = s.c;
  double v = double(input) * c[0];
  for (int i = 0; i < kSections; ++i) {
    if (!(s.active & (1u << i))) continue;
    const int at = 1 + i * 5;
    const double out = c[at] * v + z1[i];
    z1[i] = c[at + 1] * v - c[at + 3] * out + z2[i];
    z2[i] = c[at + 2] * v - c[at + 4] * out;
    v = out;
  }
  if (std::fabs(v) < kFlush) {
    flush_state(z1, z2, kSections);
    return 0;
  }
  return std::isfinite(v) ? float(v) : 0.0f;
}

float EqState::process(float input, float smoothing) {
  if (has_waiting_ && blend_ >= 1) {
    has_waiting_ = false;
    begin(waiting_);
  }
  const float now = run(input, current_, z1_, z2_);
  if (blend_ >= 1) return now;
  const float before = run(input, previous_, b1_, b2_);
  const float r = before + (now - before) * blend_;
  blend_ = std::min(1.0f, blend_ + smoothing);
  return r;
}

namespace {
// One biquad section (transposed direct form II, double state) over a block.
inline void section_block(float* x, int n, const float* c, double& z1, double& z2) {
  const double b0 = c[0], b1 = c[1], b2 = c[2], a1 = c[3], a2 = c[4];
  double s1 = z1, s2 = z2;
  for (int i = 0; i < n; ++i) {
    const double v = x[i];
    const double out = b0 * v + s1;
    s1 = b1 * v - a1 * out + s2;
    s2 = b2 * v - a2 * out;
    x[i] = float(out);
  }
  z1 = s1;
  z2 = s2;
}
}  // namespace

namespace {

struct Cascade {
  double b0, b1, b2, a1, a2, s1, s2;
};

template <int s, int S>
inline void stage(Cascade* c, double* pipe, float* x, int j, double gain) {
  const double v = s == 0 ? double(x[j]) * gain : pipe[s];
  Cascade& k = c[s];
  const double out = k.b0 * v + k.s1;
  k.s1 = k.b1 * v - k.a1 * out + k.s2;
  k.s2 = k.b2 * v - k.a2 * out;
  if constexpr (s == S - 1) x[j] = float(out);
  else pipe[s + 1] = out;
}

// Steady state: every section has a sample; stages run last-to-first, unrolled.
template <int S, std::size_t... I>
inline void steady(Cascade* c, double* pipe, float* x, int n, double gain, std::index_sequence<I...>) {
  for (int i = S - 1; i < n; ++i) (stage<int(S - 1 - I), S>(c, pipe, x, i - int(S - 1 - I), gain), ...);
}

#if defined(KINEX_AUDIO_DOT_SSE)
// Steady state with two sections per SSE2 register (S = 2P): lane 0 = section 2p,
// lane 1 = section 2p + 1. The same operations in the same order as stage().
template <int P>
void steady_sse(Cascade* c, double* pipe, float* x, int n, double gain) {
  __m128d b0[P], b1[P], b2[P], a1[P], a2[P], s1[P], s2[P], out[P];
  for (int p = 0; p < P; ++p) {
    const Cascade &lo = c[2 * p], &hi = c[2 * p + 1];
    b0[p] = _mm_set_pd(hi.b0, lo.b0);
    b1[p] = _mm_set_pd(hi.b1, lo.b1);
    b2[p] = _mm_set_pd(hi.b2, lo.b2);
    a1[p] = _mm_set_pd(hi.a1, lo.a1);
    a2[p] = _mm_set_pd(hi.a2, lo.a2);
    s1[p] = _mm_set_pd(hi.s1, lo.s1);
    s2[p] = _mm_set_pd(hi.s2, lo.s2);
    out[p] = _mm_set_pd(pipe[2 * p + 2], pipe[2 * p + 1]);
  }
  for (int i = 2 * P - 1; i < n; ++i) {
    for (int p = P - 1; p >= 0; --p) {
      const __m128d v = p == 0 ? _mm_unpacklo_pd(_mm_set_sd(double(x[i]) * gain), out[0])
                               : _mm_shuffle_pd(out[p > 0 ? p - 1 : 0], out[p], 1);
      const __m128d o = _mm_add_pd(_mm_mul_pd(b0[p], v), s1[p]);
      s1[p] = _mm_add_pd(_mm_sub_pd(_mm_mul_pd(b1[p], v), _mm_mul_pd(a1[p], o)), s2[p]);
      s2[p] = _mm_sub_pd(_mm_mul_pd(b2[p], v), _mm_mul_pd(a2[p], o));
      out[p] = o;
    }
    x[i - (2 * P - 1)] = float(_mm_cvtsd_f64(_mm_unpackhi_pd(out[P - 1], out[P - 1])));
  }
  for (int p = 0; p < P; ++p) {
    double l[2];
    _mm_storeu_pd(l, s1[p]);
    c[2 * p].s1 = l[0];
    c[2 * p + 1].s1 = l[1];
    _mm_storeu_pd(l, s2[p]);
    c[2 * p].s2 = l[0];
    c[2 * p + 1].s2 = l[1];
    _mm_storeu_pd(l, out[p]);
    pipe[2 * p + 1] = l[0];
    pipe[2 * p + 2] = l[1];
  }
}
#endif

template <int S>
void cascade_fixed(float* x, int n, double gain, const SectionRef* sec) {
  Cascade c[S];
  double pipe[S + 1] = {};
  for (int s = 0; s < S; ++s)
    c[s] = Cascade{sec[s].c[0], sec[s].c[1], sec[s].c[2], sec[s].c[3], sec[s].c[4], *sec[s].z1, *sec[s].z2};
  auto generic = [&](int i) {
    for (int s = S - 1; s >= 0; --s) {
      const int j = i - s;
      if (j < 0 || j >= n) continue;
      const double v = s == 0 ? double(x[j]) * gain : pipe[s];
      Cascade& k = c[s];
      const double out = k.b0 * v + k.s1;
      k.s1 = k.b1 * v - k.a1 * out + k.s2;
      k.s2 = k.b2 * v - k.a2 * out;
      if (s == S - 1) x[j] = float(out);
      else pipe[s + 1] = out;
    }
  };
  if (n < S) {
    for (int i = 0; i < n + S - 1; ++i) generic(i);
  } else {
    for (int i = 0; i < S - 1; ++i) generic(i);  // filling the pipe
#if defined(KINEX_AUDIO_DOT_SSE)
    if constexpr (S % 2 == 0) steady_sse<S / 2>(c, pipe, x, n, gain);
    else steady<S>(c, pipe, x, n, gain, std::make_index_sequence<S>{});
#else
    steady<S>(c, pipe, x, n, gain, std::make_index_sequence<S>{});
#endif
    for (int i = n; i < n + S - 1; ++i) generic(i);  // draining it
  }
  for (int s = 0; s < S; ++s) {
    *sec[s].z1 = c[s].s1;
    *sec[s].z2 = c[s].s2;
  }
}

}  // namespace

void cascade_block(float* x, int n, double gain, const SectionRef* sec, int count) {
#if defined(KINEX_AUDIO_DOT_SSE)
  // An odd cascade gets a pass-through section, so sections pair up in SSE registers.
  static const float kIdentity[5] = {1, 0, 0, 0, 0};
  SectionRef padded[9];
  double pad1 = 0, pad2 = 0;
  if (count % 2 == 1 && count < 8) {
    for (int i = 0; i < count; ++i) padded[i] = sec[i];
    padded[count] = SectionRef{kIdentity, &pad1, &pad2};
    sec = padded;
    ++count;
  }
#endif
  switch (count) {
    case 0:
      if (gain != 1.0)
        for (int i = 0; i < n; ++i) x[i] = float(double(x[i]) * gain);
      return;
    case 1: return cascade_fixed<1>(x, n, gain, sec);
    case 2: return cascade_fixed<2>(x, n, gain, sec);
    case 3: return cascade_fixed<3>(x, n, gain, sec);
    case 4: return cascade_fixed<4>(x, n, gain, sec);
    case 5: return cascade_fixed<5>(x, n, gain, sec);
    case 6: return cascade_fixed<6>(x, n, gain, sec);
    case 7: return cascade_fixed<7>(x, n, gain, sec);
    default: return cascade_fixed<8>(x, n, gain, sec);
  }
}

bool EqState::gather(SectionRef* out, int& count, double& gain) {
  if (has_waiting_ && blend_ >= 1) {
    has_waiting_ = false;
    begin(waiting_);
  }
  if (blend_ < 1) return false;
  count = 0;
  gain = 1.0;
  if (current_.key == 0) return true;
  gain = current_.c[0];
  for (int s = 0; s < kSections; ++s)
    if (current_.active & (1u << s)) out[count++] = SectionRef{current_.c.data() + 1 + s * 5, &z1_[s], &z2_[s]};
  return true;
}

void EqState::settle(float* x, int n) {
  bool bad = false;
  for (int i = 0; i < n; ++i) bad = bad || !std::isfinite(x[i]);
  if (bad) {  // a non-finite input: silence and a clean state, like process()
    for (int i = 0; i < n; ++i) x[i] = 0;
    for (int s = 0; s < kSections; ++s) z1_[s] = z2_[s] = b1_[s] = b2_[s] = 0;
  }
  flush_state(z1_, z2_, kSections);
}

int AirShelfState::gather(SectionRef* out, const float* c) {
  if (c == nullptr) return 0;
  for (int s = 0; s < air_shelf::kSections; ++s) out[s] = SectionRef{c, &z1_[s], &z2_[s]};
  return air_shelf::kSections;
}

void AirShelfState::settle() {
  for (int s = 0; s < air_shelf::kSections; ++s)
    if (!std::isfinite(z1_[s]) || !std::isfinite(z2_[s])) z1_[s] = z2_[s] = 0;
  flush_state(z1_, z2_, air_shelf::kSections);
}

void EqState::process_block(float* x, int n, float smoothing) {
  if (blend_ < 1 || has_waiting_) {  // crossfade: the exact per-sample path
    for (int i = 0; i < n; ++i) x[i] = process(x[i], smoothing);
    return;
  }
  if (current_.key == 0) return;
  const ShelfCoeffs& c = current_.c;
  const float g = c[0];
  for (int i = 0; i < n; ++i) x[i] *= g;
  for (int s = 0; s < kSections; ++s)
    if (current_.active & (1u << s)) section_block(x, n, c.data() + 1 + s * 5, z1_[s], z2_[s]);
  bool bad = false;
  for (int i = 0; i < n; ++i) bad = bad || !std::isfinite(x[i]);
  if (bad) {  // a non-finite input: silence and a clean state, like process()
    for (int i = 0; i < n; ++i) x[i] = 0;
    for (int s = 0; s < kSections; ++s) z1_[s] = z2_[s] = 0;
  }
  flush_state(z1_, z2_, kSections);
}

void EqState::clear() {
  current_ = previous_ = Shape{};
  has_waiting_ = false;
  clear_memory();
}

void EqState::clear_memory() {
  if (has_waiting_) {
    current_ = waiting_;
    has_waiting_ = false;
  }
  previous_ = current_;
  blend_ = 1;
  for (int i = 0; i < kSections; ++i) z1_[i] = z2_[i] = b1_[i] = b2_[i] = 0;
}

// ---- Air -----------------------------------------------------------------------

namespace {
constexpr double kT0 = 273.15, kPRef = 101.325, kR = 8.314462618, kMDry = 0.0289647, kMH2O = 0.018016;

double vapor_fraction(double temp_c, double humidity, double pressure) {
  const double t = temp_c + kT0;
  const double psat = kPRef * std::pow(10.0, -6.8346 * std::pow(273.16 / t, 1.261) + 4.6151);
  const double x = (std::clamp(humidity, 0.0, 100.0) / 100) * psat / std::max(1.0, pressure);
  return std::clamp(x, 0.0, 0.9);
}
}  // namespace

double Air::absorption(double f, double temp_c, double humidity, double pressure) {
  const double t = temp_c + kT0;
  const double pa = pressure / kPRef;
  const double tr = t / 293.15;
  const double h = 100 * vapor_fraction(temp_c, humidity, pressure);
  const double fr_o = pa * (24 + 4.04e4 * h * (0.02 + h) / (0.391 + h));
  const double fr_n = pa * std::pow(tr, -0.5) * (9 + 280 * h * std::exp(-4.170 * (std::pow(tr, -1.0 / 3) - 1)));
  const double f2 = f * f;
  const double classic = 1.84e-11 / pa * std::sqrt(tr);
  const double oxygen = 0.01275 * std::exp(-2239.1 / t) / (fr_o + f2 / fr_o);
  const double nitrogen = 0.1068 * std::exp(-3352.0 / t) / (fr_n + f2 / fr_n);
  return 8.686 * f2 * (classic + std::pow(tr, -2.5) * (oxygen + nitrogen));
}

Air::Air(float temperature_c, float humidity_percent, float pressure_kpa) {
  const double xw = vapor_fraction(temperature_c, humidity_percent, pressure_kpa);
  const double m = (1 - xw) * kMDry + xw * kMH2O;
  const double gamma = (1 - xw) * 1.4 + xw * 1.33;
  speed_ = float(std::sqrt(gamma * kR * (temperature_c + kT0) / m));
  for (int b = 0; b < kBands; ++b)
    db_per_m_[b] = float(absorption(kBandHz[b], temperature_c, humidity_percent, pressure_kpa));
  high_extra_ = float(std::max(0.0, absorption(kHighFrequency, temperature_c, humidity_percent, pressure_kpa) -
                                        db_per_m_[kBands - 1]));
}

float Air::gain(int band, float distance) const {
  return float(std::pow(10.0, -(double(db_per_m_[band]) * distance) / 20.0));
}

float Air::high_extra_db(float distance) const {
  return std::isfinite(distance) && distance > 0 ? high_extra_ * distance : 0.0f;
}

// ---- AirShelf ------------------------------------------------------------------

namespace air_shelf {

namespace {
constexpr double kCorner = 14000;

double mag_db(const double c[5], double frequency, int rate) {
  const double w = 2 * kPi * frequency / rate;
  const double cr = std::cos(w), ci = -std::sin(w), cr2 = std::cos(2 * w), ci2 = -std::sin(2 * w);
  const double nr = c[0] + c[1] * cr + c[2] * cr2, ni = c[1] * ci + c[2] * ci2;
  const double dr = 1 + c[3] * cr + c[4] * cr2, di = c[3] * ci + c[4] * ci2;
  return 10 * std::log10(std::max(1e-30, (nr * nr + ni * ni) / std::max(1e-30, dr * dr + di * di)));
}

// RBJ high shelf, slope 1.
void rbj(double gain_db, int rate, double out[5]) {
  const double a = std::pow(10.0, gain_db / 40);
  const double w = 2 * kPi * kCorner / rate, cs = std::cos(w);
  const double alpha = std::sin(w) / 2 * std::sqrt(2.0);
  const double root = 2 * std::sqrt(a) * alpha;
  const double a0 = (a + 1) - (a - 1) * cs + root;
  out[0] = a * ((a + 1) + (a - 1) * cs + root) / a0;
  out[1] = -2 * a * ((a - 1) + (a + 1) * cs) / a0;
  out[2] = a * ((a + 1) + (a - 1) * cs - root) / a0;
  out[3] = 2 * ((a - 1) - (a + 1) * cs) / a0;
  out[4] = ((a + 1) - (a - 1) * cs - root) / a0;
}
}  // namespace

double magnitude_db(const float c[5], double frequency, int rate) {
  const double d[5] = {c[0], c[1], c[2], c[3], c[4]};
  return mag_db(d, frequency, rate);
}

bool design(float drop_db, int rate, float out[5]) {
  if (!(drop_db >= kMinDb)) return false;
  const double target = -std::min(double(kMaxDb), double(drop_db)) / kSections;
  double gain = 2 * target, prev_gain = 0, prev_error = -target;
  double c[5];
  for (int i = 0; i < 20; ++i) {
    rbj(gain, rate, c);
    const double error = mag_db(c, Air::kHighFrequency, rate) - mag_db(c, 8000, rate) - target;
    if (std::fabs(error) < 1e-4) break;
    const double slope = (error - prev_error) / (gain - prev_gain);
    prev_gain = gain;
    prev_error = error;
    const double step = std::fabs(slope) > 1e-9 ? error / slope : error;
    gain = std::max(-120.0, gain - step);
  }
  rbj(gain, rate, c);
  for (int i = 0; i < 5; ++i) out[i] = float(c[i]);
  return true;
}

void compensation(const float* shelf, int rate, float out[kBands]) {
  for (int b = 0; b < kBands; ++b)
    out[b] = shelf == nullptr ? 1.0f : float(std::pow(10.0, -kSections * magnitude_db(shelf, kBandHz[b], rate) / 20));
}

}  // namespace air_shelf

float AirShelfState::process(float input, const float* c) {
  if (c == nullptr) return input;
  double y = input;
  for (int s = 0; s < air_shelf::kSections; ++s) {
    const double x = y;
    y = c[0] * x + z1_[s];
    z1_[s] = c[1] * x - c[3] * y + z2_[s];
    z2_[s] = c[2] * x - c[4] * y;
  }
  if (std::fabs(y) < kFlush) flush_state(z1_, z2_, air_shelf::kSections);
  return std::isfinite(y) ? float(y) : 0.0f;
}

void AirShelfState::process_block(float* x, int n, const float* c) {
  if (c == nullptr) return;
  for (int s = 0; s < air_shelf::kSections; ++s) section_block(x, n, c, z1_[s], z2_[s]);
  bool bad = false;
  for (int i = 0; i < n; ++i) bad = bad || !std::isfinite(x[i]);
  if (bad) {
    for (int i = 0; i < n; ++i) x[i] = 0;
    for (int s = 0; s < air_shelf::kSections; ++s) z1_[s] = z2_[s] = 0;
  }
  flush_state(z1_, z2_, air_shelf::kSections);
}

void AirShelfState::clear() {
  for (int s = 0; s < air_shelf::kSections; ++s) z1_[s] = z2_[s] = 0;
}

// ---- Sinc ----------------------------------------------------------------------

namespace sinc {

namespace {
constexpr int kStepsPerOctave = 16;
const double kLogStep = std::log(2.0) / kStepsPerOctave;

void make_kernel(int taps, int phases, double cutoff, float* out) {
  const int left = taps / 2 - 1;
  for (int phase = 0; phase < phases; ++phase) {
    const double fraction = double(phase) / phases;
    double sum = 0;
    float* k = out + std::size_t(phase) * taps;
    for (int i = 0; i < taps; ++i) {
      const double distance = i - left - fraction;
      const double u = distance / (taps / 2.0);
      const double window = std::fabs(u) >= 1 ? 0 : 0.42 + 0.5 * std::cos(kPi * u) + 0.08 * std::cos(2 * kPi * u);
      const double arg = kPi * cutoff * distance;
      const double s = std::fabs(arg) < 1e-12 ? cutoff : cutoff * std::sin(arg) / arg;
      k[i] = float(s * window);
      sum += k[i];
    }
    for (int i = 0; i < taps; ++i) k[i] /= float(sum);
  }
}

struct Tables {
  std::vector<float> banks;  // (kStepsPerOctave * 5 + 1) x kPhases x kTaps
  std::vector<float> frac;
  int bank_count = kStepsPerOctave * 5 + 1;
  Tables() {
    banks.resize(std::size_t(bank_count) * kPhases * kTaps);
    for (int i = 0; i < bank_count; ++i)
      make_kernel(kTaps, kPhases, 0.94 / std::exp(i * kLogStep), banks.data() + std::size_t(i) * kPhases * kTaps);
    frac.resize(std::size_t(kFracPhases) * kFracTaps);
    make_kernel(kFracTaps, kFracPhases, 0.999, frac.data());
  }
};

const Tables& tables() {
  static const Tables t;
  return t;
}
}  // namespace

void init() { (void)tables(); }

const float* bank(double ratio) {
  const Tables& t = tables();
  int index = ratio <= 1 ? 0 : int(std::ceil(std::log(ratio) / kLogStep));
  index = std::clamp(index, 0, t.bank_count - 1);
  return t.banks.data() + std::size_t(index) * kPhases * kTaps;
}

const float* fractional() { return tables().frac.data(); }

}  // namespace sinc

}  // namespace d3::audio
