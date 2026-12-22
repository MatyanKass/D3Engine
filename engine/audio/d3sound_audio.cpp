// See d3sound_audio.h.
#include "audio/d3sound_audio.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "audio/acoustic_geometry.h"
#include "audio/engine.h"
#include "core/log.h"
#include "d3sound/d3sound.h"
#include "scene/scene.h"

namespace d3::audio {

namespace {

constexpr float kCentre = 0.70710678f;  // each ear's share of a sound straight ahead, as in the mixer
constexpr float kQuietModal = 1e-4f;
constexpr double kStale = 0.1;          // s without update(): start sounds at once (splash screen, pause)

using Clock = std::chrono::steady_clock;

// Audio thread: struck-body sound, decaying sines.
struct ModalPlayer {
  double re[kModes]{}, im[kModes]{}, rot_re[kModes]{}, rot_im[kModes]{};
  std::uint64_t left = 0;

  void set(const ModalSpec& m) {
    double longest = 0;
    for (int i = 0; i < kModes; ++i) {
      const double w = 6.283185307179586 * std::clamp(double(m.freq[i]), 0.0, 0.45 * kRate) / kRate;
      const double r = std::exp(-std::max(0.0, double(m.decay[i])) / kRate);
      rot_re[i] = r * std::cos(w);
      rot_im[i] = r * std::sin(w);
      re[i] = std::isfinite(m.gain[i]) ? m.gain[i] : 0.0;
      im[i] = 0;
      if (m.gain[i] > kQuietModal && m.decay[i] > 0)
        longest = std::max(longest, std::log(double(m.gain[i]) / kQuietModal) / double(m.decay[i]));
    }
    left = std::uint64_t(std::min(longest, 10.0) * kRate) + 1;
  }
  static std::uint32_t read(void* user, float* out, std::uint32_t frames) {
    ModalPlayer& p = *static_cast<ModalPlayer*>(user);
    const std::uint32_t n = std::uint32_t(std::min<std::uint64_t>(frames, p.left));
    for (std::uint32_t k = 0; k < n; ++k) {
      double s = 0;
      for (int i = 0; i < kModes; ++i) {
        const double a = p.re[i] * p.rot_re[i] - p.im[i] * p.rot_im[i];
        p.im[i] = p.re[i] * p.rot_im[i] + p.im[i] * p.rot_re[i];
        p.re[i] = a;
        s += p.im[i];
      }
      out[k] = float(s);
    }
    p.left -= n;
    return n;
  }
};

// Audio thread: music from the decoder's ring.
struct RingPlayer {
  Stream* stream = nullptr;
  std::uint64_t at = 0;

  static std::uint32_t read(void* user, float* out, std::uint32_t frames) {
    RingPlayer& p = *static_cast<RingPlayer*>(user);
    const bool complete = p.stream->complete();  // before written(): the last frames count
    const std::uint32_t n = std::uint32_t(std::min<std::uint64_t>(frames, p.stream->written() - p.at));
    const float* ring = p.stream->ring();
    for (std::uint32_t k = 0; k < n; ++k) {
      const std::size_t i = std::size_t((p.at + k) % Stream::kCapacity) * 2;
      out[2 * k] = ring[i];
      out[2 * k + 1] = ring[i + 1];
    }
    p.at += n;
    p.stream->set_consumed(p.at);
    if (complete || n == frames) return n;
    std::fill(out + 2 * std::size_t(n), out + 2 * std::size_t(frames), 0.0f);  // the decoder is late
    return frames;
  }
};

class D3SoundAudio final : public AudioCore {
 public:
  explicit D3SoundAudio(int max_voices) : AudioCore(max_voices), extra_(slots_.size()) {}
  ~D3SoundAudio() override {
    close_device();
    d3s_engine_destroy(engine_);
  }

  bool create(std::string& error) {
    d3s_config c = d3s_config_default();
    c.sample_rate = kRate;
    c.max_voices = c.active_voices = std::uint32_t(slots_.size());  // stealing is decided in AudioCore
    c.worker_threads = 0;
    c.sim_budget_ms = 0;
    c.min_distance = 0.01f;
    const d3s_result r = d3s_engine_create(&c, &engine_);
    if (r != D3S_OK) {
      error = std::string("D3 Sound: ") + d3s_result_string(r);
      return false;
    }
    d3s_engine_set_air(engine_, 20, 50, 101.325f);
    d3s_engine_set_reverb(engine_, D3S_REVERB_OFF);
    return true;
  }

  const char* backend_name() const override { return "d3sound"; }
  double time() const override { return double(frames_.load(std::memory_order_relaxed)) / kRate; }

  bool open_device(std::string& error) override {
    if (device_open()) return true;
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    if (d3s_engine_set_workers(engine_, std::clamp(cores / 4, 1u, 2u), 100) != D3S_OK)
      Log::warn("audio: no worker threads for D3 Sound, rooms are computed on the game thread");
    if (!AudioCore::open_device(error)) {
      d3s_engine_set_workers(engine_, 0, 0);
      return false;
    }
    listen();
    return true;
  }
  void close_device() override {
    const bool was = device_open();
    AudioCore::close_device();
    if (was) d3s_engine_set_workers(engine_, 0, 0);
  }
  void render(float* interleaved, int frames) override {
    listen();
    AudioCore::render(interleaved, frames);
  }

  bool set_head(const std::string& path, std::string& error) override {
    head_.clear();
    if (path.empty()) {
      d3s_engine_set_hrtf(engine_, nullptr);
      return true;
    }
    std::filesystem::path full;
    if (!project_file(path, full, error)) return false;
    head_ = full;
    return !geometry_ || load_head(error);  // else when somebody listens: reading it takes a while
  }

  void measure(D3SoundStats& out) const {
    d3s_stats s;
    d3s_engine_get_stats(engine_, &s);
    if (geometry_) {
      out.still = geometry_->stats().still;
      out.moving = geometry_->stats().moving;
      out.rebuilds = geometry_->stats().rebuilds;
    }
    out.rooms = int(s.field_slots);
    out.simulations = int(s.sims_done);
    out.rt60 = s.rt60[3];
  }
  bool occlusion(std::uint32_t voice, float& db) const {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      d3s_voice_info info;
      if (!slots_[i].used || slots_[i].id != voice || d3s_voice_get_info(engine_, extra_[i].voice, &info) != D3S_OK)
        continue;
      db = info.occlusion_db;
      return true;
    }
    return false;
  }

 private:
  struct Extra {  // beside every GVoice
    d3s_voice voice = 0;
    bool waiting = false;  // for the next flush()
    bool flat = false;
    int group = 0;
    EntityId owner = kNoEntity;  // whose collider the sound comes from
    ModalPlayer modal;
    RingPlayer ring;
  };

  bool load_head(std::string& error) {
    constexpr std::uintmax_t kMost = 64u << 20;
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(head_, ec);
    std::vector<char> bytes;
    if (!ec && size > 0 && size <= kMost) {
      bytes.resize(std::size_t(size));
      std::ifstream in(head_, std::ios::binary);
      if (!in.read(bytes.data(), std::streamsize(size))) bytes.clear();
    }
    d3s_hrtf* head = nullptr;
    d3s_result r = bytes.empty() ? D3S_ERR_ARGUMENT : d3s_hrtf_create(bytes.data(), bytes.size(), kRate, &head);
    if (r == D3S_OK) r = d3s_engine_set_hrtf(engine_, head);
    d3s_hrtf_destroy(head);
    if (r != D3S_OK) error = "'" + head_.filename().string() + "' is not a usable HRTF bank (D3HR, 48 kHz)";
    return r == D3S_OK;
  }

  // Somebody listens from now on.
  void listen() {
    if (geometry_) return;
    std::string error;
    if (!head_.empty() && !load_head(error)) Log::warn("audio: {}", error);
    geometry_ = std::make_unique<AcousticGeometry>();
    d3s_engine_set_reverb(engine_, D3S_REVERB_CONVOLUTION);
  }

  void mix(float* interleaved, int frames) override {
    const auto t = Clock::now();
    d3s_engine_render(engine_, interleaved, std::uint32_t(frames));
    const float used = std::chrono::duration<float>(Clock::now() - t).count() * kRate / float(std::max(1, frames));
    load_.store(load_.load(std::memory_order_relaxed) * 0.95f + used * 0.05f, std::memory_order_relaxed);
    frames_.fetch_add(std::uint64_t(frames), std::memory_order_relaxed);
  }
  void skip(int frames) override {
    d3s_engine_render(engine_, nullptr, std::uint32_t(frames));
    frames_.fetch_add(std::uint64_t(frames), std::memory_order_relaxed);
  }

  void start(int slot) override {
    extra_[std::size_t(slot)].owner = slots_[std::size_t(slot)].play.entity;
    extra_[std::size_t(slot)].group = 0;
    extra_[std::size_t(slot)].waiting = true;
    waiting_ = true;
    if (device_open() && !updating_ && std::chrono::duration<double>(Clock::now() - updated_).count() > kStale)
      before_render();
  }

  struct Heard {
    d3s_vec3 position{};
    float gain = 0, reverb = 0;
  };
  Heard heard(const GVoice& g, const Extra& x) const {
    Heard h;
    const float volume = std::clamp(g.play.volume, 0.0f, 4.0f);
    if (x.flat) {
      const bool stereo = g.stream || (g.clip && g.clip->stereo);
      h.gain = stereo ? volume : volume * kCentre;
      return h;
    }
    const vec2 at = geometry_ ? geometry_->emission_point(x.owner, x.group, g.play.pos, ears_) : g.play.pos;
    h.position = {at.x, at.y, 0};
    const float d = std::hypot(g.play.pos.x - listener_.x, g.play.pos.y - listener_.y);
    // The game's distance law, not 1/r: undo the library's own 1/r over the 3D distance.
    const float dx = at.x - ears_.x, dy = at.y - ears_.y;
    const float r = std::sqrt(dx * dx + dy * dy + pan_depth_ * pan_depth_);
    h.gain = kCentre * volume * distance_gain(d, g.play.min_distance, g.play.max_distance) * r;
    const bool dry = zone_active_ && active_preset_ == "none";
    h.reverb = g.play.bus == "sfx" && !dry ? active_wet_ : 0.0f;
    return h;
  }

  void change(int slot, bool) override {
    const GVoice& g = slots_[std::size_t(slot)];
    const Extra& x = extra_[std::size_t(slot)];
    const d3s_voice v = x.voice;
    if (!v) return;
    const Heard h = heard(g, x);
    d3s_voice_set_gain(engine_, v, h.gain);
    d3s_voice_set_pitch(engine_, v, g.play.pitch);
    if (x.flat) return;
    d3s_voice_set_position(engine_, v, h.position);
    d3s_voice_set_reverb(engine_, v, h.reverb);
  }

  void fade_out(int slot, float seconds) override {
    Extra& x = extra_[std::size_t(slot)];
    if (x.voice) {
      d3s_voice_fade_out(engine_, x.voice, seconds);
    } else {  // never got to sound
      x.waiting = false;
      finish_voice(slot, slots_[std::size_t(slot)].id, false);
    }
  }

  bool send_bus(int bus, float volume) override {
    if (bus < 0) d3s_engine_set_master(engine_, volume);
    else d3s_engine_set_bus_gain(engine_, bus, volume);
    return true;
  }
  void reverb_preset_changed(const std::string&) override {}  // the geometry reads it every step

  void poll() override {
    d3s_event e;
    while (d3s_engine_poll_event(engine_, &e)) {
      const int slot = int(e.user >> 32);
      if (slot >= int(slots_.size()) || extra_[std::size_t(slot)].voice != e.voice) continue;
      extra_[std::size_t(slot)].voice = 0;
      finish_voice(slot, std::uint32_t(e.user), e.reason == D3S_END_FINISHED);
    }
  }

  void mix_stats(Stats& s) const override {
    d3s_stats d;
    d3s_engine_get_stats(engine_, &d);
    s.audible_slots = int(d.active_voices);
    s.load = load_.load(std::memory_order_relaxed);
  }

  void clip_loaded(Clip& c) override {
    std::vector<float> both;
    if (c.stereo) {
      both.resize(c.frames * 2);
      for (std::size_t i = 0; i < c.frames; ++i) {
        both[2 * i] = c.left[i];
        both[2 * i + 1] = c.right[i];
      }
    }
    d3s_sound* s = d3s_sound_create(c.stereo ? both.data() : c.left.data(), std::uint32_t(c.frames), c.stereo ? 2 : 1, kRate);
    if (!s) return;  // empty or out of memory: launch() reports the voice as over
    c.native = std::shared_ptr<void>(s, [](void* p) { d3s_sound_destroy(static_cast<d3s_sound*>(p)); });
    c.native_bytes = c.frames * sizeof(float) * (c.stereo ? 3 : 1);
    c.left = {};
    c.right = {};
  }

  // Hands the new voices over; they sound together from the next d3s_engine_update.
  void flush() {
    if (!waiting_) return;
    waiting_ = false;
    for (int i = 0; i < int(slots_.size()); ++i) {
      Extra& x = extra_[std::size_t(i)];
      if (!x.waiting) continue;
      x.waiting = false;
      launch(i);
      const GVoice& g = slots_[std::size_t(i)];
      if (!x.voice) finish_voice(i, g.id, g.clip && g.clip->frames == 0);  // nothing to play: it is over
    }
  }
  void launch(int slot) {
    const GVoice& g = slots_[std::size_t(slot)];
    Extra& x = extra_[std::size_t(slot)];
    x.flat = !g.play.spatial;  // for the life of the voice (docs/audio.md)
    const Heard h = heard(g, x);
    d3s_voice_params p = d3s_voice_params_default();
    if (g.modal) {
      x.modal.set(g.modal_spec);
      p.stream = &ModalPlayer::read;
      p.stream_user = &x.modal;
      p.stream_channels = 1;
    } else if (g.stream) {
      x.ring = {g.stream.get(), 0};
      p.stream = &RingPlayer::read;
      p.stream_user = &x.ring;
      p.stream_channels = 2;
    } else {
      p.sound = g.clip ? static_cast<d3s_sound*>(g.clip->native.get()) : nullptr;
      p.loop = g.play.loop;
    }
    p.position = h.position;
    p.gain = h.gain;
    p.reverb = h.reverb;
    p.pitch = g.play.pitch;
    p.flat = x.flat;
    p.min_distance = 0.01f;
    p.group = x.group;
    p.bus = std::max(0, bus_index(g.play.bus));
    p.priority = g.play.priority;
    p.user = std::uint64_t(slot) << 32 | g.id;
    x.voice = d3s_voice_play(engine_, &p);
  }

  void before_render() override {  // sounds started since the last update()
    if (!waiting_) return;
    flush();
    d3s_engine_update(engine_, 0);
  }

  void scene_changed(const AudioFrame& f) override {
    updating_ = true;
    ears_ = listener_;
    if (geometry_) {
      AcousticGeometry::Input in{f.scene, f.cells, listener_, listener_entity_, pan_depth_, global_room(), f.dt};
      if (geometry_->update(in)) d3s_engine_set_scene(engine_, geometry_->scene());
      ears_ = geometry_->free_point(listener_);
      d3s_engine_set_listener_group(engine_, AcousticGeometry::group_of(f.scene, listener_entity_));
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].used || !slots_[i].play.spatial) continue;
        extra_[i].owner = AcousticGeometry::owner_of(f.scene, slots_[i].play.entity);
        if (extra_[i].waiting) extra_[i].group = body_of(f.scene, slots_[i]);
      }
    }
    d3s_engine_set_listener(engine_, {ears_.x, ears_.y, pan_depth_}, {0, 0, -1}, {0, 1, 0});
    d3s_engine_set_propagation(engine_, propagation_delay_, propagation_delay_);
  }

  void after_update(const AudioFrame& f) override {
    flush();
    d3s_engine_update(engine_, float(f.dt));
    updated_ = Clock::now();
    updating_ = false;
  }

  // The body a sound comes from: it does not stand in its own way.
  int body_of(const Scene& scene, const GVoice& g) const {
    if (!g.modal) return AcousticGeometry::group_of(scene, g.play.entity);
    // Two bodies met: the one nearer to the listener would be in the way.
    EntityId best = kNoEntity;
    float nearest = 0;
    for (const EntityId id : g.struck) {
      if (id == kNoEntity || !scene.find(id)) continue;
      const vec2 p = scene.world_transform(id).pos;
      const float d = std::hypot(p.x - ears_.x, p.y - ears_.y);
      if (best == kNoEntity || d < nearest) {
        best = id;
        nearest = d;
      }
    }
    return AcousticGeometry::group_of(scene, best);
  }

  d3s_engine* engine_ = nullptr;
  std::filesystem::path head_;  // measured head to load; empty = computed
  std::unique_ptr<AcousticGeometry> geometry_;  // null: headless, nobody listens
  std::vector<Extra> extra_;                    // by slot; never resized (the audio thread reads it)
  vec2 ears_{};
  bool waiting_ = false, updating_ = false;
  Clock::time_point updated_{};
  std::atomic<std::uint64_t> frames_{0};
  std::atomic<float> load_{0};
};

}  // namespace

std::unique_ptr<IAudioRuntime> make_d3sound_audio(int max_voices, std::string& error) {
  auto a = std::make_unique<D3SoundAudio>(max_voices);
  if (!a->create(error)) return nullptr;
  return a;
}

bool d3sound_stats(const IAudioRuntime& audio, D3SoundStats& out) {
  const auto* a = dynamic_cast<const D3SoundAudio*>(&audio);
  if (a) a->measure(out);
  return a != nullptr;
}

bool d3sound_occlusion(const IAudioRuntime& audio, std::uint32_t voice, float& db) {
  const auto* a = dynamic_cast<const D3SoundAudio*>(&audio);
  return a && a->occlusion(voice, db);
}

}  // namespace d3::audio
