// The built-in mixer backend: spatial laws and commands to the audio thread. See engine.h.
#include "audio/engine.h"

#include <algorithm>
#include <cmath>

namespace d3::audio {

namespace {

constexpr float kItdMax = 0.00066f;  // s, largest interaural time difference (Woodworth, 9 cm head)
constexpr float kPi = 3.14159265358979f;

bool finite(float v) { return std::isfinite(v); }

}  // namespace

// The max-distance fade alone (the reverb send ignores 1/r: diffuse field).
float edge_fade(float d, float max_distance) {
  if (d >= max_distance) return 0.0f;
  const float start = 0.8f * max_distance;
  if (d <= start) return 1.0f;
  const float t = (max_distance - d) / (max_distance - start);
  return t * t * (3 - 2 * t);
}

float distance_gain(float d, float min_distance, float max_distance) {
  if (!finite(d) || d >= max_distance) return 0.0f;
  const float g = d <= min_distance ? 1.0f : min_distance / d;
  return g * edge_fade(d, max_distance);
}

void pan_gains(float dx, float dy, float pan_depth, float& left, float& right, float& pan) {
  const float r = std::sqrt(dx * dx + dy * dy + pan_depth * pan_depth);
  pan = r > 0 ? std::clamp(dx / r, -1.0f, 1.0f) : 0.0f;
  const float theta = (pan + 1.0f) * kPi * 0.25f;
  left = std::cos(theta);
  right = std::sin(theta);
}

AudioEngine::AudioEngine(int max_voices)
    : AudioCore(max_voices), mixer_(int(slots_.size())), sent_(slots_.size()) {
  reverb_preset_changed("none");
}

AudioEngine::~AudioEngine() { close_device(); }

void AudioEngine::skip(int frames) {
  scratch_.resize(std::size_t(kBlock) * 2);
  mixer_.render(scratch_.data(), frames);
}

void AudioEngine::set_paused(bool paused) {
  Command c;
  c.kind = Command::SetPaused;
  c.value = paused ? 1.0f : 0.0f;
  send_command(c, true);
}

// ---- Commands to the audio thread ----------------------------------------------

bool AudioEngine::send_command(const Command& c, bool must) {
  if (backlog_.empty() && mixer_.send(c)) return true;
  if (!must) {
    ++dropped_;
    return false;
  }
  if (backlog_.size() > 65536) {  // nobody renders: keep memory bounded
    ++dropped_;
    return false;
  }
  backlog_.push_back(c);
  return true;
}

void AudioEngine::flush_backlog() {
  std::size_t i = 0;
  while (i < backlog_.size() && mixer_.send(backlog_[i])) ++i;
  if (i) backlog_.erase(backlog_.begin(), backlog_.begin() + std::ptrdiff_t(i));
}

void AudioEngine::poll() {
  Event e;
  while (mixer_.receive(e)) finish_voice(int(e.slot), e.id, e.kind == Event::Ended);
}

// ---- Parameters ----------------------------------------------------------------

VoiceParams AudioEngine::compute(const GVoice& g) {
  VoiceParams p;
  const AudioPlay& a = g.play;
  p.pitch = std::clamp(a.pitch, 0.05f, 8.0f);
  const int bus = bus_index(a.bus);
  const RoomPreset* room = find_preset(active_preset_);
  const float room_send = room ? room->send * active_wet_ : 0.0f;
  const float volume = std::clamp(a.volume, 0.0f, 4.0f);
  if (!a.spatial) {
    const bool stereo = g.stream || (g.clip && g.clip->stereo);
    const float ch = stereo ? volume : volume * 0.70710678f;  // mono: equal-power centre
    p.gain_l = p.gain_r = ch;
    p.send = bus == 1 ? room_send * volume : 0.0f;
    return p;
  }
  p.spatial = true;
  const float dx = a.pos.x - listener_.x, dy = a.pos.y - listener_.y;
  const float d = std::sqrt(dx * dx + dy * dy);
  const float gd = distance_gain(d, a.min_distance, a.max_distance);
  float pl = 0.7071f, pr = 0.7071f, pan = 0;
  pan_gains(dx, dy, pan_depth_, pl, pr, pan);
  // Air: ISO 9613-1 octave losses + the shelf above 8 kHz, cached per centimetre.
  const std::int64_t key = std::int64_t(std::llround(std::min(d, 1e5f) * 100.0f));
  auto it = air_cache_.find(key);
  if (it == air_cache_.end()) {
    if (air_cache_.size() > 8192) air_cache_.clear();
    const float dq = float(key) / 100.0f;
    AirShape s;
    float bands[kBands];
    for (int b = 0; b < kBands; ++b) bands[b] = air_.gain(b, dq);
    const EqTarget plain = eq_prepare(bands);
    const float high = air_.high_extra_db(dq);
    const float continuation = high > 0 ? eq_drop_above_8k(plain) : 0.0f;
    s.shelf_on = air_shelf::design(high + continuation, kRate, s.shelf);
    if (s.shelf_on) {
      float fix[kBands];
      air_shelf::compensation(s.shelf, kRate, fix);
      for (int b = 0; b < kBands; ++b) bands[b] *= fix[b];
      s.eq = eq_prepare(bands);
    } else {
      s.eq = plain;
    }
    it = air_cache_.emplace(key, s).first;
  }
  p.eq = it->second.eq;
  p.shelf_on = it->second.shelf_on;
  std::copy(it->second.shelf, it->second.shelf + 5, p.shelf);
  const float amp = volume * gd * p.eq.level;
  p.gain_l = amp * pl;
  p.gain_r = amp * pr;
  const float base = propagation_delay_ ? d / air_.speed_of_sound() : 0.0f;
  p.delay_l = base + kItdMax * 0.5f * (1.0f + pan);
  p.delay_r = base + kItdMax * 0.5f * (1.0f - pan);
  p.send = room_send * volume * edge_fade(d, a.max_distance);
  return p;
}

namespace {
bool differs(const VoiceParams& a, const VoiceParams& b) {
  auto rel = [](float x, float y) { return std::fabs(x - y) > 1e-4f * std::max(1e-3f, std::fabs(y)); };
  return rel(a.gain_l, b.gain_l) || rel(a.gain_r, b.gain_r) || rel(a.send, b.send) || a.pitch != b.pitch ||
         std::fabs(a.delay_l - b.delay_l) > 2e-6f || std::fabs(a.delay_r - b.delay_r) > 2e-6f || a.eq.key != b.eq.key ||
         a.shelf_on != b.shelf_on || a.spatial != b.spatial;
}
}  // namespace

void AudioEngine::change(int slot, bool force) {
  GVoice& g = slots_[std::size_t(slot)];
  const VoiceParams p = compute(g);
  VoiceParams& sent = sent_[std::size_t(slot)];
  if (!force && !differs(p, sent)) return;
  Command c;
  c.kind = Command::Update;
  c.slot = std::uint16_t(slot);
  c.id = g.id;
  c.bus = std::uint8_t(std::max(0, bus_index(g.play.bus)));
  c.p = p;
  if (send_command(c, false)) sent = p;
}

void AudioEngine::start(int slot) {
  const GVoice& s = slots_[std::size_t(slot)];
  Command c;
  c.kind = Command::Play;
  c.slot = std::uint16_t(slot);
  c.id = s.id;
  c.clip = s.clip.get();
  c.stream = s.stream.get();
  c.modal = s.modal;
  c.modal_spec = s.modal_spec;
  c.loop = s.play.loop;
  c.bus = std::uint8_t(std::max(0, bus_index(s.play.bus)));
  c.p = compute(s);
  sent_[std::size_t(slot)] = c.p;
  send_command(c, true);
}

void AudioEngine::fade_out(int slot, float seconds) {
  Command c;
  c.kind = Command::Stop;
  c.slot = std::uint16_t(slot);
  c.id = slots_[std::size_t(slot)].id;
  c.value = seconds;
  send_command(c, true);
}

bool AudioEngine::send_bus(int bus, float volume) {
  Command c;
  c.value = volume;
  c.kind = bus < 0 ? Command::SetMaster : Command::SetBus;
  if (bus >= 0) c.bus = std::uint8_t(bus);
  return send_command(c, true);
}

void AudioEngine::reverb_preset_changed(const std::string& name) {
  const RoomPreset* p = find_preset(name);
  if (!p) return;
  auto it = preset_cache_.find(name);
  if (it == preset_cache_.end())
    it = preset_cache_.emplace(name, mixer_.reverb().design(p->rt60, p->mean_free_path, air_.speed_of_sound())).first;
  mixer_.reverb().publish(it->second);
}

void AudioEngine::mix_stats(Stats& s) const {
  s.audible_slots = mixer_.active_voices();
  s.load = mixer_.load();
  s.dropped_commands = dropped_;
}

}  // namespace d3::audio
