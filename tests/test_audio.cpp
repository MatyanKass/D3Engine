// Kinex audio (D3 Sound core port): golden-style checks in the spirit of the D3SoundMC
// bench (DspChecks/ReverbChecks/OutputChecks): rendered PCM and measured numbers.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "audio/clip.h"
#include "audio/dsp.h"
#include "audio/engine.h"
#include "audio/fdn.h"
#include "audio/output_stage.h"
#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "scene/scene.h"
#include "script/luau_vm.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace d3;
using namespace d3::audio;

namespace {

constexpr double kTau = 6.283185307179586;

Pcm sine(double hz, double seconds, int rate = kRate, float amp = 0.5f, int channels = 1) {
  Pcm p;
  p.rate = rate;
  p.channels = channels;
  const std::size_t n = std::size_t(seconds * rate);
  p.samples.resize(n * std::size_t(channels));
  for (std::size_t i = 0; i < n; ++i)
    for (int c = 0; c < channels; ++c) p.samples[i * std::size_t(channels) + std::size_t(c)] = amp * float(std::sin(kTau * hz * double(i) / rate));
  return p;
}

Pcm noise(double seconds, int rate, std::uint32_t seed, float amp = 0.3f) {
  Pcm p;
  p.rate = rate;
  p.channels = 1;
  std::mt19937 g(seed);
  std::uniform_real_distribution<float> u(-amp, amp);
  p.samples.resize(std::size_t(seconds * rate));
  for (float& s : p.samples) s = u(g);
  return p;
}

std::vector<float> render(AudioEngine& e, double seconds) {
  std::vector<float> out(std::size_t(seconds * kRate) * 2);
  e.render(out.data(), int(out.size() / 2));
  return out;
}

// Energy of one channel over [from, to) seconds of an interleaved stereo buffer.
double energy(const std::vector<float>& x, int ch, double from, double to) {
  double e = 0;
  const std::size_t a = std::size_t(from * kRate), b = std::min(x.size() / 2, std::size_t(to * kRate));
  for (std::size_t i = a; i < b; ++i) e += double(x[i * 2 + std::size_t(ch)]) * x[i * 2 + std::size_t(ch)];
  return e;
}

double db(double ratio) { return 10 * std::log10(std::max(ratio, 1e-300)); }

AudioPlay at(const std::string& clip, vec2 pos, float min_d = 1, float max_d = 1000) {
  AudioPlay p;
  p.clip = clip;
  p.spatial = true;
  p.has_pos = true;
  p.pos = pos;
  p.min_distance = min_d;
  p.max_distance = max_d;
  p.loop = true;
  return p;
}

std::uint32_t must_play(AudioEngine& e, const AudioPlay& p) {
  std::uint32_t v = 0;
  std::string code, err;
  const bool ok = e.play(p, v, code, err);
  INFO(code << ": " << err);
  REQUIRE(ok);
  return v;
}

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() /
           ("kinex_audio_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

}  // namespace

TEST_CASE("audio_pan_law_equal_power_at_angles") {
  // Formula: L^2 + R^2 = 1 for every pan.
  for (float dx = -30; dx <= 30; dx += 0.37f) {
    float l, r, pan;
    pan_gains(dx, 0.5f, 2.0f, l, r, pan);
    CHECK(l * l + r * r == doctest::Approx(1.0).epsilon(1e-6));
  }
  // Rendered: L/R energy of a spatial 1 kHz tone matches cos^2 / sin^2 of the pan angle.
  AudioEngine e(8);
  e.add_clip("tone", sine(1000, 1.0));
  Scene scene;
  e.update(scene);  // listener at the origin, no reverb
  const float xs[] = {-40.0f, -3.0f, -0.5f, 0.0f, 1.0f, 2.0f, 6.0f, 40.0f};
  for (const float x : xs) {
    const std::uint32_t v = must_play(e, at("tone", {x, 0.0f}, 100.0f, 1000.0f));
    const std::vector<float> out = render(e, 1.0);
    e.stop(v, 0);
    render(e, 0.1);
    float l, r, pan;
    pan_gains(x, 0, 2.0f, l, r, pan);
    const double el = energy(out, 0, 0.5, 1.0), er = energy(out, 1, 0.5, 1.0);
    const double share = el / (el + er);
    INFO("x=" << x << " pan=" << pan << " left share=" << share << " expected " << l * l);
    CHECK(share == doctest::Approx(double(l) * l).epsilon(0.005));
  }
}

TEST_CASE("audio_distance_curve_inverse_with_air_and_fade") {
  CHECK(distance_gain(0.5f, 1, 50) == 1.0f);
  CHECK(distance_gain(1.0f, 1, 50) == 1.0f);
  CHECK(distance_gain(2.0f, 1, 50) == doctest::Approx(0.5));
  CHECK(distance_gain(20.0f, 1, 50) == doctest::Approx(0.05));
  CHECK(distance_gain(50.0f, 1, 50) == 0.0f);
  CHECK(distance_gain(1e9f, 1, 50) == 0.0f);
  CHECK(distance_gain(std::numeric_limits<float>::quiet_NaN(), 1, 50) == 0.0f);
  float prev = 2;
  for (float d = 0; d < 60; d += 0.05f) {
    const float g = distance_gain(d, 1, 50);
    CHECK(g <= prev);
    prev = g;
  }
  // Rendered amplitude at 1 kHz: 1/d times the ISO 9613-1 air loss at 1 kHz.
  AudioEngine e(8);
  e.add_clip("tone", sine(1000, 1.0));
  Scene scene;
  e.update(scene);
  const Air air;
  double ref = 0;
  for (const float d : {1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f}) {
    const std::uint32_t v = must_play(e, at("tone", {0.0f, d}, 1.0f, 1000.0f));
    const std::vector<float> out = render(e, 1.0);
    e.stop(v, 0);
    render(e, 0.2);
    const double en = energy(out, 0, 0.5, 1.0) + energy(out, 1, 0.5, 1.0);
    if (d == 1.0f) ref = en;
    // 1/d and the ISO 9613-1 loss at 1 kHz (octave shapes are quantized to 1/4 dB).
    const double expect_db = 20 * std::log10(1.0 / d) - air.db_per_meter(3) * (d - 1.0);
    INFO("d=" << d << " measured " << db(en / ref) << " dB, expected " << expect_db);
    CHECK(std::fabs(db(en / ref) - expect_db) < 0.3);
  }
}

TEST_CASE("audio_fdn_decay_matches_rt60_within_10_percent") {
  for (const float rt : {0.5f, 1.0f, 2.5f}) {
    Fdn fdn;
    float rt60[kBands];
    std::fill(rt60, rt60 + kBands, rt);
    fdn.configure(rt60, 8.0f, 343.0f);
    const int n = int(rt * 2.2f * kRate);
    std::vector<float> in(std::size_t(n), 0.0f), l(std::size_t(n), 0.0f), r(std::size_t(n), 0.0f);
    in[0] = 1.0f;
    for (int at = 0; at < n; at += kBlock) {
      const int m = std::min(kBlock, n - at);
      fdn.process(in.data() + at, l.data() + at, r.data() + at, m, 1.0f);
    }
    // Schroeder backward integration; T30 fit from -5 to -35 dB.
    std::vector<double> sch(std::size_t(n) + 1, 0.0);
    for (int i = n - 1; i >= 0; --i)
      sch[std::size_t(i)] = sch[std::size_t(i) + 1] + double(l[std::size_t(i)]) * l[std::size_t(i)] +
                            double(r[std::size_t(i)]) * r[std::size_t(i)];
    int t5 = -1, t35 = -1;
    for (int i = 0; i < n; ++i) {
      const double level = db(sch[std::size_t(i)] / sch[0]);
      if (t5 < 0 && level <= -5) t5 = i;
      if (t35 < 0 && level <= -35) {
        t35 = i;
        break;
      }
    }
    REQUIRE(t5 >= 0);
    REQUIRE(t35 > t5);
    const double measured = 2.0 * double(t35 - t5) / kRate;
    MESSAGE("FDN RT60 target " << rt << " s, measured (T30) " << measured << " s");
    CHECK(measured == doctest::Approx(rt).epsilon(0.10));
    // Every line's loop gain matches the octave targets (frequency-dependent fit).
    float hall[kBands] = {2.6f, 2.4f, 2.2f, 2.0f, 1.8f, 1.5f, 1.1f};
    fdn.configure(hall, 12.0f, 343.0f);
    for (int line = 0; line < Fdn::N; ++line)
      for (int b = 0; b < kBands; ++b) {
        const double got_db = 20 * std::log10(fdn.feedback_gain(line, kBandHz[b]));
        const double rt_fit = -60.0 * fdn.delay_samples(line) / (kRate * got_db);
        CHECK(rt_fit == doctest::Approx(hall[b]).epsilon(0.10));
      }
  }
}

TEST_CASE("audio_fdn_unit_energy_per_unit_send") {
  // D3 Sound calibration: each ear gets unit energy per unit input energy (white send).
  Fdn fdn;
  float rt60[kBands];
  std::fill(rt60, rt60 + kBands, 1.0f);
  fdn.configure(rt60, 8.0f, 343.0f);
  const int n = 6 * kRate;
  std::vector<float> in(std::size_t(n), 0.0f), l(std::size_t(n), 0.0f), r(std::size_t(n), 0.0f);
  std::mt19937 g(7);
  std::normal_distribution<float> nd(0, 0.1f);
  for (int i = 0; i < 2 * kRate; ++i) in[std::size_t(i)] = nd(g);
  for (int at = 0; at < n; at += kBlock) fdn.process(in.data() + at, l.data() + at, r.data() + at, kBlock, 1.0f);
  double ein = 0, el = 0, er = 0;
  for (int i = 0; i < n; ++i) {
    ein += double(in[std::size_t(i)]) * in[std::size_t(i)];
    el += double(l[std::size_t(i)]) * l[std::size_t(i)];
    er += double(r[std::size_t(i)]) * r[std::size_t(i)];
  }
  MESSAGE("FDN energy gain L " << db(el / ein) << " dB, R " << db(er / ein) << " dB");
  CHECK(std::fabs(db(el / ein)) < 1.5);
  CHECK(std::fabs(db(er / ein)) < 1.5);
}

TEST_CASE("audio_section_cascade_matches_sample_by_sample") {
  // The pipelined/SSE cascade gives the same numbers as the plain per-sample recursion.
  std::mt19937 g(9);
  std::uniform_real_distribution<float> u(-1, 1);
  for (int count = 0; count <= 8; ++count)
    for (const int n : {1, 3, 7, 8, 9, 480}) {
      float coef[8][5];
      for (int s = 0; s < count; ++s) {  // stable sections: poles inside the unit circle
        coef[s][0] = 0.9f + 0.1f * u(g);
        coef[s][1] = 0.3f * u(g);
        coef[s][2] = 0.2f * u(g);
        coef[s][3] = -1.2f + 0.2f * u(g);
        coef[s][4] = 0.5f + 0.1f * u(g);
      }
      std::vector<float> x(std::size_t(n) * 3), y;
      for (float& v : x) v = u(g);
      // Reference.
      double z1[8] = {}, z2[8] = {};
      std::vector<float> ref(x.size());
      for (std::size_t i = 0; i < x.size(); ++i) {
        double v = double(x[i]) * 0.75;
        for (int s = 0; s < count; ++s) {
          const double out = coef[s][0] * v + z1[s];
          z1[s] = coef[s][1] * v - coef[s][3] * out + z2[s];
          z2[s] = coef[s][2] * v - coef[s][4] * out;
          v = out;
        }
        ref[i] = float(v);
      }
      // Blocks of n with state carried between them.
      double w1[8] = {}, w2[8] = {};
      SectionRef sec[8];
      for (int s = 0; s < count; ++s) sec[s] = SectionRef{coef[s], &w1[s], &w2[s]};
      y = x;
      for (std::size_t at = 0; at < y.size(); at += std::size_t(n)) cascade_block(y.data() + at, n, 0.75, sec, count);
      double maxerr = 0;
      for (std::size_t i = 0; i < y.size(); ++i) maxerr = std::max(maxerr, double(std::fabs(y[i] - ref[i])));
      INFO("sections " << count << " block " << n);
      CHECK(maxerr == 0.0);
    }
}

TEST_CASE("audio_limiter_never_exceeds_ceiling") {
  OutputStage os;
  std::mt19937 g(3);
  std::uniform_real_distribution<float> u(-1, 1);
  float peak = 0;
  std::vector<float> l(kBlock), r(kBlock);
  for (int block = 0; block < 400; ++block) {
    for (int i = 0; i < kBlock; ++i) {
      const float scale = (block % 7 == 3) ? 50.0f : (block % 5 == 1 ? 0.2f : 3.0f);
      l[std::size_t(i)] = u(g) * scale;
      r[std::size_t(i)] = (i % 97 == 0) ? 1e4f : u(g) * scale;  // isolated spikes
    }
    os.process(l.data(), r.data(), kBlock, 1.0f);
    for (int i = 0; i < kBlock; ++i) peak = std::max({peak, std::fabs(l[std::size_t(i)]), std::fabs(r[std::size_t(i)])});
  }
  MESSAGE("limiter output peak " << peak << " (ceiling " << OutputStage::kCeiling << ")");
  CHECK(peak <= OutputStage::kCeiling * (1.0f + 1e-6f));
  // Quiet input passes untouched (after the 1 ms look-ahead).
  OutputStage clean;
  std::vector<float> a(kBlock * 4), b(kBlock * 4);
  for (std::size_t i = 0; i < a.size(); ++i) a[i] = b[i] = 0.5f * float(std::sin(kTau * 440.0 * double(i) / kRate));
  const std::vector<float> ref = a;
  clean.process(a.data(), b.data(), int(a.size()), 1.0f);
  double err = 0;
  for (std::size_t i = OutputStage::kLookahead + 2000; i < a.size(); ++i)
    err = std::max(err, double(std::fabs(a[i] - ref[i - OutputStage::kLookahead])));
  CHECK(err < 1e-3);
}

TEST_CASE("audio_resampler_snr") {
  // 44.1 kHz -> 48 kHz (the D3 Sound sinc bank), compared with the ideal 48 kHz tone.
  for (const double hz : {440.0, 1000.0, 8000.0}) {
    const Pcm in = sine(hz, 2.0, 44100, 0.5f);
    const Pcm out = to_engine_rate(in);
    REQUIRE(out.rate == kRate);
    CHECK(double(out.frames()) == doctest::Approx(2.0 * kRate).epsilon(0.001));
    double sig = 0, err = 0;
    for (std::size_t i = 4000; i + 4000 < out.frames(); ++i) {
      const double ref = 0.5 * std::sin(kTau * hz * double(i) / kRate);
      sig += ref * ref;
      err += (out.samples[i] - ref) * (out.samples[i] - ref);
    }
    const double snr = db(sig / err);
    MESSAGE("resampler 44.1->48 kHz, " << hz << " Hz: SNR " << snr << " dB");
    CHECK(snr > 90.0);
  }
  // Pitch on the audio thread (pitch 1.37 of a 1 kHz clip): residual after fitting 1.37 kHz.
  AudioEngine e(4);
  e.add_clip("tone", sine(1000, 3.0, kRate, 0.3f));
  AudioPlay p;
  p.clip = "tone";
  p.pitch = 1.37f;
  p.bus = "ui";
  must_play(e, p);
  const std::vector<float> out = render(e, 1.0);
  double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0;
  const std::size_t a = 4800, b = 40000;
  for (std::size_t i = a; i < b; ++i) {
    const double s = std::sin(kTau * 1370.0 * double(i) / kRate), c = std::cos(kTau * 1370.0 * double(i) / kRate);
    ss += s * s;
    cc += c * c;
    sc += s * c;
    xs += out[i * 2] * s;
    xc += out[i * 2] * c;
  }
  const double det = ss * cc - sc * sc, ka = (xs * cc - xc * sc) / det, kb = (xc * ss - xs * sc) / det;
  double sig = 0, err = 0;
  for (std::size_t i = a; i < b; ++i) {
    const double fit = ka * std::sin(kTau * 1370.0 * double(i) / kRate) + kb * std::cos(kTau * 1370.0 * double(i) / kRate);
    sig += fit * fit;
    err += (out[i * 2] - fit) * (out[i * 2] - fit);
  }
  MESSAGE("pitch 1.37 on the audio thread (nearest of 128 kernel phases): SNR " << db(sig / err) << " dB");
  CHECK(db(sig / err) > 60.0);
}

namespace {

// A small moving scene with reverb; the same calls give the same bits.
std::vector<float> render_scene() {
  AudioEngine e(32);
  e.add_clip("noise", noise(0.7, 44100, 11));
  e.add_clip("tone", sine(330, 1.3, 22050, 0.4f, 2));
  Scene scene;
  const EntityId lst = scene.create("Listener");
  scene.find(lst)->transform = Transform2D{};
  scene.find(lst)->audio_listener = AudioListener{};
  const EntityId zone = scene.create("Hall");
  scene.find(zone)->transform = Transform2D{};
  scene.find(zone)->audio_zone = AudioZone{ReverbPreset::Hall, {50, 50}, 1.0f};
  std::vector<EntityId> movers;
  for (int i = 0; i < 6; ++i) {
    const EntityId id = scene.create("Src" + std::to_string(i));
    Entity& en = *scene.find(id);
    en.transform = Transform2D{};
    en.transform->pos = {float(i * 3 - 8), float(i % 3)};
    AudioSource s;
    s.clip = i % 2 ? "tone" : "noise";
    s.loop = true;
    s.pitch = 0.8f + 0.1f * float(i);
    en.audio_source = s;
    movers.push_back(id);
  }
  AudioPlay music;
  music.clip = "tone";
  music.bus = "music";
  music.loop = true;
  std::vector<float> out;
  std::vector<float> block(kBlock * 2);
  for (int step = 0; step < 300; ++step) {  // 3 s
    for (std::size_t k = 0; k < movers.size(); ++k)
      scene.find(movers[k])->transform->pos.x += 0.05f * float(int(k) - 2);
    e.update(scene);
    if (step == 10) {
      std::uint32_t v;
      std::string c, er;
      e.play(music, v, c, er);
    }
    e.render(block.data(), kBlock);
    out.insert(out.end(), block.begin(), block.end());
  }
  return out;
}

}  // namespace

TEST_CASE("audio_offline_render_is_bit_exact") {
  const std::vector<float> a = render_scene();
  const std::vector<float> b = render_scene();
  REQUIRE(a.size() == b.size());
  CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
  CHECK(energy(a, 0, 0.5, 3.0) > 1.0);
  CHECK(energy(a, 1, 0.5, 3.0) > 1.0);
}

TEST_CASE("audio_no_nan_with_silence_or_huge_gains") {
  {
    AudioEngine e(4);
    Scene scene;
    e.update(scene);
    const std::vector<float> out = render(e, 1.0);
    for (float v : out) REQUIRE(v == 0.0f);
  }
  AudioEngine e(8);
  Pcm bad = sine(200, 1.0, kRate, 16.0f);
  bad.samples[100] = std::numeric_limits<float>::quiet_NaN();
  bad.samples[200] = std::numeric_limits<float>::infinity();
  bad.samples[300] = 1e30f;
  bad.samples[400] = -std::numeric_limits<float>::infinity();
  e.add_clip("bad", bad);
  Scene scene;
  e.update(scene);
  REQUIRE(e.set_reverb("cave", 2.0f));
  REQUIRE(e.set_bus_volume("master", 4.0f));
  REQUIRE(e.set_bus_volume("sfx", 4.0f));
  AudioPlay p = at("bad", {0.1f, 0.0f}, 1, 100);
  p.volume = 4;
  must_play(e, p);
  AudioPlay q;
  q.clip = "bad";
  q.volume = 4;
  q.pitch = 7.9f;
  q.loop = true;
  must_play(e, q);
  const std::vector<float> out = render(e, 3.0);
  float peak = 0;
  for (float v : out) {
    REQUIRE(std::isfinite(v));
    peak = std::max(peak, std::fabs(v));
  }
  CHECK(peak <= OutputStage::kCeiling * (1.0f + 1e-6f));
  CHECK(peak > 0.5f);
  // Non-finite parameters are refused, not rendered.
  AudioPlay nan = at("bad", {std::numeric_limits<float>::quiet_NaN(), 0});
  std::uint32_t v;
  std::string code, err;
  CHECK_FALSE(e.play(nan, v, code, err));
  CHECK(code == "InvalidParams");
  CHECK_FALSE(e.set_bus_volume("sfx", std::numeric_limits<float>::infinity()));
  // The FDN and output stage survive non-finite input.
  Fdn fdn;
  std::vector<float> in(kBlock, std::numeric_limits<float>::quiet_NaN()), l(kBlock, 0.0f), r(kBlock, 0.0f);
  fdn.process(in.data(), l.data(), r.data(), kBlock, 1.0f);
  for (int i = 0; i < kBlock; ++i) CHECK((std::isfinite(l[std::size_t(i)]) && std::isfinite(r[std::size_t(i)])));
}

TEST_CASE("audio_voice_limit_with_priorities") {
  AudioEngine e(4);
  e.add_clip("tone", sine(500, 2.0));
  Scene scene;
  e.update(scene);
  AudioPlay p;
  p.clip = "tone";
  p.loop = true;
  p.priority = 100;
  std::uint32_t first = must_play(e, p);
  for (int i = 0; i < 3; ++i) must_play(e, p);
  render(e, 0.05);
  // Full: a lower priority sound is refused.
  AudioPlay low = p;
  low.priority = 50;
  std::uint32_t v = 0;
  std::string code, err;
  CHECK_FALSE(e.play(low, v, code, err));
  CHECK(code == "VoiceLimit");
  // A higher one steals the oldest of the lowest.
  AudioPlay high = p;
  high.priority = 200;
  const std::uint32_t h = must_play(e, high);
  render(e, 0.2);
  const auto ended = e.take_ended();
  REQUIRE(ended.size() == 1);
  CHECK(ended[0].voice == first);
  CHECK(ended[0].reason == "stolen");
  int live = 0;
  bool has_high = false;
  for (const auto& info : e.voices()) {
    live += info.stopping ? 0 : 1;
    has_high = has_high || info.id == h;
  }
  CHECK(live == 4);
  CHECK(has_high);
}

TEST_CASE("audio_wav_and_ogg_loading") {
  TempDir dir;
  // 16-bit and float WAV round trip through the writer and the decoder.
  const Pcm s = sine(440, 0.25, 22050, 0.5f, 2);
  for (const int bits : {16, 32}) {
    const fs::path f = dir.path / ("t" + std::to_string(bits) + ".wav");
    std::string err;
    REQUIRE(write_wav(f, s.samples.data(), s.frames(), 2, 22050, bits, err));
    std::vector<std::uint8_t> bytes;
    REQUIRE(read_file(f, bytes, err));
    Pcm d;
    REQUIRE(decode_wav(bytes.data(), bytes.size(), d, err));
    CHECK(d.rate == 22050);
    CHECK(d.channels == 2);
    REQUIRE(d.frames() == s.frames());
    double maxerr = 0;
    for (std::size_t i = 0; i < d.samples.size(); ++i) maxerr = std::max(maxerr, double(std::fabs(d.samples[i] - s.samples[i])));
    CHECK(maxerr < (bits == 16 ? 1.0 / 16000 : 1e-7));
  }
  // 24-bit PCM by hand: -1, 0, +0.5.
  std::vector<std::uint8_t> w = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
                                 1, 0, 1, 0, 0x80, 0xBB, 0, 0, 0, 0, 0, 0, 3, 0, 24, 0, 'd', 'a', 't', 'a', 9, 0, 0, 0,
                                 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40};
  Pcm d24;
  std::string err;
  REQUIRE(decode_wav(w.data(), w.size(), d24, err));
  REQUIRE(d24.samples.size() == 3);
  CHECK(d24.samples[0] == -1.0f);
  CHECK(d24.samples[1] == 0.0f);
  CHECK(d24.samples[2] == 0.5f);
  // Garbage is an error, not a crash.
  std::vector<std::uint8_t> junk(64, 0x5A);
  Pcm j;
  CHECK_FALSE(decode_audio(junk.data(), junk.size(), j, err));
  std::vector<std::uint8_t> trunc(w.begin(), w.begin() + 30);
  CHECK_FALSE(decode_wav(trunc.data(), trunc.size(), j, err));
  // OGG Vorbis (stb_vorbis): 1.5 s of 440 Hz, 44.1 kHz stereo.
  const fs::path ogg = fs::path(KINEX_SOURCE_DIR) / "tests/data/audio/tone440_44k1.ogg";
  std::vector<std::uint8_t> ob;
  REQUIRE(read_file(ogg, ob, err));
  Pcm o;
  REQUIRE(decode_audio(ob.data(), ob.size(), o, err));
  CHECK(o.rate == 44100);
  CHECK(o.channels == 2);
  CHECK(double(o.frames()) == doctest::Approx(1.5 * 44100).epsilon(0.01));
  int crossings = 0;
  for (std::size_t i = 1; i < o.frames(); ++i)
    crossings += (o.samples[(i - 1) * 2] < 0) != (o.samples[i * 2] < 0) ? 1 : 0;
  CHECK(crossings / 2.0 / 1.5 == doctest::Approx(440).epsilon(0.02));
  // Clips load from the project folder only.
  fs::create_directories(dir.path / "sfx");
  REQUIRE(write_wav(dir.path / "sfx/beep.wav", s.samples.data(), s.frames(), 2, 22050, 16, err));
  AudioEngine e(4);
  e.set_root(dir.path);
  AudioPlay p;
  p.clip = "sfx/beep.wav";
  must_play(e, p);
  std::uint32_t v;
  std::string code;
  p.clip = "../outside.wav";
  CHECK_FALSE(e.play(p, v, code, err));
  CHECK(code == "InvalidParams");
  p.clip = "sfx/missing.wav";
  CHECK_FALSE(e.play(p, v, code, err));
  CHECK(code == "NotFound");
  AudioEngine none(4);
  p.clip = "sfx/beep.wav";
  CHECK_FALSE(none.play(p, v, code, err));
  CHECK(code == "NoProjectRoot");
}

TEST_CASE("audio_streaming_ogg_music") {
  AudioEngine e(4);
  e.set_root(fs::path(KINEX_SOURCE_DIR) / "tests/data/audio");
  AudioPlay p;
  p.clip = "tone440_44k1.ogg";
  p.stream = true;
  p.bus = "music";
  const std::uint32_t once = must_play(e, p);
  const std::vector<float> out = render(e, 2.0);
  CHECK(energy(out, 0, 0.1, 1.4) > 100.0);
  CHECK(energy(out, 0, 1.6, 2.0) < 1e-6);
  auto ended = e.take_ended();
  REQUIRE(ended.size() == 1);
  CHECK(ended[0].voice == once);
  CHECK(ended[0].reason == "ended");
  // Looping stream keeps going past its length (gapless resampler across the loop).
  p.loop = true;
  must_play(e, p);
  const std::vector<float> loop = render(e, 4.0);
  CHECK(energy(loop, 0, 3.5, 4.0) > 30.0);
  CHECK(e.take_ended().empty());
}

TEST_CASE("audio_physics_contact_hook") {
  AudioEngine e(8);
  e.add_clip("knock", sine(300, 0.2));
  Scene scene;
  const EntityId crate = scene.create("Crate");
  scene.find(crate)->transform = Transform2D{};
  AudioSource s;
  s.clip = "knock";
  s.impact = true;
  s.impact_impulse = 2.0f;
  scene.find(crate)->audio_source = s;
  e.update(scene);
  CHECK(e.wants_contact_sounds());
  CHECK(e.voices().empty());  // impact sources do not autoplay
  ContactSound c;
  c.a = crate;
  c.b = 99;
  c.impulse = 1.0f;
  c.pos = {3, 0};
  e.on_contact_sound(c);
  auto v = e.voices();
  REQUIRE(v.size() == 1);
  CHECK(v[0].volume == doctest::Approx(0.5));
  CHECK(v[0].entity == crate);
  // Tiny impacts stay silent.
  c.impulse = 0.001f;
  e.on_contact_sound(c);
  CHECK(e.voices().size() == 1);
  // physics_sounds: modal synthesis (D3 Physics impactVoice) for contacts without clips.
  const EntityId lst = scene.create("Ears");
  scene.find(lst)->audio_listener = AudioListener{true, true, 2.0f};
  e.update(scene);
  ContactSound m;
  m.a = 50;
  m.b = 51;
  m.impulse = 3.0f;
  m.size_a = 0.4f;
  m.size_b = 2.0f;
  m.sound_speed_a = m.sound_speed_b = 5000.0f;  // steel
  m.loss_a = m.loss_b = 0.001f;
  m.pos = {-2, 1};
  e.on_contact_sound(m);
  v = e.voices();
  REQUIRE(v.size() == 2);
  CHECK(v[1].modal);
  const ModalSpec spec = AudioEngine::impact_voice(5000.0f, 0.001f, 0.4f, 3.0f);
  CHECK(spec.freq[0] == doctest::Approx(0.1028 * 5000 / 0.4));
  CHECK(spec.freq[1] == doctest::Approx(0.1028 * 5000 / 0.4 * 2.756));
  const std::vector<float> out = render(e, 4.0);  // steel rings for about 3 s
  for (float x : out) REQUIRE(std::isfinite(x));
  CHECK(energy(out, 0, 0.0, 0.5) > 0.01);
  const auto ended = e.take_ended();
  CHECK(ended.size() == 2);  // the knock and the modal ring both finish
}

TEST_CASE("audio_commands_through_the_registry") {
  Registry reg;
  register_builtin_commands(reg);
  Journal journal(reg);
  Scene scene;
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  journal.bind(ctx);
  Result r = reg.call(ctx, "audio.play", json{{"clip", "beep"}}, Author::Agent);
  CHECK(r.error_code == "NoAudio");
  AudioEngine e(8);
  e.add_clip("beep", sine(880, 0.5));
  ctx.audio = &e;
  r = reg.call(ctx, "audio.play", json{{"clip", "beep"}, {"bus", "ui"}, {"loop", true}}, Author::Agent);
  REQUIRE(r.ok);
  const std::uint32_t voice = r.value["voice"].get<std::uint32_t>();
  r = reg.call(ctx, "audio.play_at", json{{"clip", "beep"}}, Author::Agent);
  CHECK(r.error_code == "InvalidParams");  // neither pos nor entity
  r = reg.call(ctx, "audio.play_at", json{{"clip", "beep"}, {"pos", {4, 1}}, {"max_distance", 30}}, Author::Script);
  REQUIRE(r.ok);
  r = reg.call(ctx, "audio.play_at", json{{"clip", "nope.wav"}, {"pos", {4, 1}}}, Author::Agent);
  CHECK_FALSE(r.ok);
  r = reg.call(ctx, "audio.list_voices", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["voices"].size() == 2);
  CHECK(r.value["voices"][1]["spatial"] == true);
  CHECK(r.value["max_voices"] == 8);
  r = reg.call(ctx, "audio.set_volume", json{{"voice", voice}, {"volume", 0.25}, {"pitch", 1.2}}, Author::Agent);
  CHECK(r.ok);
  r = reg.call(ctx, "audio.set_volume", json{{"voice", 9999}, {"volume", 0.25}}, Author::Agent);
  CHECK(r.error_code == "NotFound");
  r = reg.call(ctx, "audio.set_bus_volume", json{{"bus", "music"}, {"volume", 0.5}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["previous"] == 1.0);
  r = reg.call(ctx, "audio.set_bus_volume", json{{"bus", "drums"}, {"volume", 0.5}}, Author::Agent);
  CHECK(r.error_code == "InvalidParams");
  r = reg.call(ctx, "audio.set_reverb", json{{"preset", "hall"}, {"wet", 0.8}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["active"] == "hall");
  r = reg.call(ctx, "audio.stop", json{{"voice", voice}, {"all", true}}, Author::Agent);
  CHECK(r.error_code == "InvalidParams");
  r = reg.call(ctx, "audio.stop", json{{"all", true}, {"fade", 0.1}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["stopped"] == 2);
  render(e, 0.5);
  const auto ended = e.take_ended();
  CHECK(ended.size() == 2);
  for (const auto& x : ended) CHECK(x.reason == "stopped");
}

TEST_CASE("audio_sound_ended_reaches_scripts") {
  Registry reg;
  register_builtin_commands(reg);
  Journal journal(reg);
  Scene scene;
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  journal.bind(ctx);
  AudioEngine e(8);
  e.add_clip("blip", sine(600, 0.1));
  ctx.audio = &e;
  LuauVM vm;
  vm.bind(&ctx, {});
  REQUIRE(vm.run_string(1, "Player", "scripts/p.luau", R"(
    local v = kinex.audio.play({clip = "blip", bus = "ui"}).voice
    kinex.SoundEnded:Connect(function(voice, entity, reason)
      kinex.scene.create_entity({name = "ended " .. tostring(voice == v) .. " " .. reason})
    end)
  )"));
  CHECK(vm.errors().empty());
  render(e, 0.3);
  for (const SoundEnded& s : e.take_ended())
    vm.emit(ScriptEvent{"SoundEnded", kNoEntity, nlohmann::json::array({s.voice, s.entity, s.reason})});
  CHECK(vm.errors().empty());
  bool found = false;
  for (const auto& [id, en] : scene.entities()) found = found || en.name == "ended true ended";
  CHECK(found);
}

TEST_CASE("audio_sdl_device_with_the_dummy_driver") {
  // The real-time path (SDL3 audio stream callback, decoder thread) without speakers.
#ifdef _WIN32
  _putenv_s("SDL_AUDIO_DRIVER", "dummy");
#else
  setenv("SDL_AUDIO_DRIVER", "dummy", 1);
#endif
  AudioEngine e(4);
  std::string err;
  if (!e.open_device(err)) {
    MESSAGE("no SDL audio in this build/machine: " << err);
    return;
  }
  CHECK(e.device_open());
  e.add_clip("blip", sine(500, 0.1));
  AudioPlay p;
  p.clip = "blip";
  p.bus = "ui";
  const std::uint32_t v = must_play(e, p);
  std::vector<SoundEnded> ended;
  for (int i = 0; i < 300 && ended.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ended = e.take_ended();
  }
  REQUIRE(ended.size() == 1);
  CHECK(ended[0].voice == v);
  CHECK(e.time() > 0.09);
  e.close_device();
  CHECK_FALSE(e.device_open());
}

TEST_CASE("audio_perf_128_voices_10_seconds") {
  AudioEngine e(128);
  e.add_clip("noise", noise(2.0, 44100, 5));
  e.add_clip("tone", sine(220, 1.7, 22050, 0.3f));
  e.add_clip("music", sine(110, 4.0, 48000, 0.2f, 2));
  Scene scene;
  e.update(scene);
  REQUIRE(e.set_reverb("hall", 1.0f));
  std::mt19937 g(1);
  std::uniform_real_distribution<float> u(-40, 40);
  for (int i = 0; i < 128; ++i) {
    AudioPlay p;
    if (i < 4) {
      p.clip = "music";
      p.bus = "music";
    } else {
      p = at(i % 3 ? "noise" : "tone", {u(g), u(g) * 0.5f}, 1.0f, 60.0f);
      if (i % 4 == 0) p.pitch = 0.8f + float(i % 7) * 0.07f;  // a quarter run the sinc pitch path
    }
    p.loop = true;
    p.volume = 0.05f;
    p.priority = 100;
    must_play(e, p);
  }
  std::vector<float> block(kBlock * 2);
  // CPU time of this thread (other processes on the machine do not count); wall time too.
  auto cpu_now = [] {
#ifdef _WIN32
    FILETIME c, x, k, u;
    GetThreadTimes(GetCurrentThread(), &c, &x, &k, &u);
    return double((std::uint64_t(u.dwHighDateTime) << 32) | u.dwLowDateTime) * 1e-7 +
           double((std::uint64_t(k.dwHighDateTime) << 32) | k.dwLowDateTime) * 1e-7;
#else
    return double(std::clock()) / CLOCKS_PER_SEC;
#endif
  };
  const double c0 = cpu_now();
  const auto t0 = std::chrono::steady_clock::now();
  for (int b = 0; b < 1000; ++b) {  // 10 s
    if (b % 2 == 0) e.update(scene);
    e.render(block.data(), kBlock);
  }
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double sec = cpu_now() - c0;
  int audible = 0;
  for (const auto& v : e.voices()) audible += v.distance < 60 ? 1 : 0;
  MESSAGE("perf: 10 s at 128 voices (" << audible << " in range, 32 pitched, hall reverb): CPU " << sec * 1000
                                       << " ms = " << sec / 10.0 * 100 << " % of real time (wall " << wall * 1000
                                       << " ms)");
#ifdef NDEBUG
  CHECK(sec < 0.20 * 10.0);
#endif

  // Worst case, reported only: every spatial voice moves all the time (no settled fast
  // path: per-sample Doppler glide, per-sample kernels, shape crossfades).
  AudioEngine m(128);
  m.add_clip("noise", noise(2.0, 44100, 5));
  m.add_clip("tone", sine(220, 1.7, 22050, 0.3f));
  Scene moving;
  REQUIRE(m.set_reverb("hall", 1.0f));
  std::vector<EntityId> ids;
  for (int i = 0; i < 128; ++i) {
    const EntityId id = moving.create("S" + std::to_string(i));
    Entity& en = *moving.find(id);
    en.transform = Transform2D{};
    en.transform->pos = {u(g), u(g) * 0.5f};
    AudioSource src;
    src.clip = i % 3 ? "noise" : "tone";
    src.loop = true;
    src.volume = 0.05f;
    src.max_distance = 60.0f;
    if (i % 4 == 0) src.pitch = 0.8f + float(i % 7) * 0.07f;
    en.audio_source = src;
    ids.push_back(id);
  }
  const double m0 = cpu_now();
  for (int b = 0; b < 1000; ++b) {
    if (b % 2 == 0) {
      for (std::size_t k = 0; k < ids.size(); ++k) moving.find(ids[k])->transform->pos.x += 0.02f * float(int(k % 9) - 4);
      m.update(moving);
    }
    m.render(block.data(), kBlock);
  }
  const double msec = cpu_now() - m0;
  MESSAGE("perf worst case: 128 voices all moving (up to 8 m/s): CPU " << msec * 1000 << " ms = " << msec / 10.0 * 100
                                                                         << " % of real time");
}
