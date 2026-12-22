// Game-thread side of the sound engine. See engine.h.
#include "audio/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "core/log.h"
#include "core/paths.h"
#include "scene/scene.h"

#ifdef KINEX_AUDIO_SDL
#include <SDL3/SDL.h>
#endif

namespace d3::audio {

namespace fs = std::filesystem;

namespace {

constexpr float kItdMax = 0.00066f;  // s, largest interaural time difference (Woodworth, 9 cm head)
constexpr float kPi = 3.14159265358979f;
constexpr int kMaxContactSoundsPerStep = 16;

const RoomPreset kPresets[] = {
    {"none", {0.3f, 0.3f, 0.3f, 0.3f, 0.3f, 0.3f, 0.3f}, 3.0f, 0.0f},
    {"small_room", {0.55f, 0.5f, 0.45f, 0.4f, 0.38f, 0.33f, 0.28f}, 2.5f, 0.30f},
    {"hall", {2.6f, 2.4f, 2.2f, 2.0f, 1.8f, 1.5f, 1.1f}, 12.0f, 0.35f},
    {"cave", {4.0f, 3.8f, 3.5f, 3.2f, 2.8f, 2.2f, 1.6f}, 6.0f, 0.45f},
    {"outdoor", {0.9f, 0.8f, 0.7f, 0.6f, 0.5f, 0.4f, 0.3f}, 30.0f, 0.06f},
};

const char* preset_name(ReverbPreset p) {
  switch (p) {
    case ReverbPreset::None: return "none";
    case ReverbPreset::SmallRoom: return "small_room";
    case ReverbPreset::Hall: return "hall";
    case ReverbPreset::Cave: return "cave";
    case ReverbPreset::Outdoor: return "outdoor";
  }
  return "none";
}

int bus_index(const std::string& bus) {  // mixer bus: music 0, sfx 1, ui 2; -1 = unknown
  if (bus == "music") return 0;
  if (bus == "sfx") return 1;
  if (bus == "ui") return 2;
  return -1;
}

const char* bus_name(AudioBus b) { return b == AudioBus::Music ? "music" : b == AudioBus::Ui ? "ui" : "sfx"; }

bool finite(float v) { return std::isfinite(v); }

// The max-distance fade alone (the reverb send ignores 1/r: diffuse field).
float edge_fade(float d, float max_distance) {
  if (d >= max_distance) return 0.0f;
  const float start = 0.8f * max_distance;
  if (d <= start) return 1.0f;
  const float t = (max_distance - d) / (max_distance - start);
  return t * t * (3 - 2 * t);
}

AudioPlay play_of(const AudioSource& s) {
  AudioPlay p;
  p.clip = s.clip;
  p.volume = s.volume;
  p.pitch = s.pitch;
  p.loop = s.loop;
  p.spatial = s.spatial;
  p.stream = s.stream;
  p.min_distance = s.min_distance;
  p.max_distance = s.max_distance;
  p.bus = bus_name(s.bus);
  p.priority = s.priority;
  return p;
}

}  // namespace

const RoomPreset* find_preset(const std::string& name) {
  for (const RoomPreset& p : kPresets)
    if (name == p.name) return &p;
  return nullptr;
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
    : max_voices_(std::clamp(max_voices, 1, 1024)), mixer_(std::clamp(max_voices, 1, 1024) + kSpareSlots) {
  slots_.resize(std::size_t(mixer_.slots()));
  scratch_.assign(std::size_t(kBlock) * 2, 0.0f);
  apply_preset("none");
}

AudioEngine::~AudioEngine() { close_device(); }

// ---- Output --------------------------------------------------------------------

#ifdef KINEX_AUDIO_SDL
struct DeviceAccess {
  static void SDLCALL feed(void* user, SDL_AudioStream* stream, int additional, int /*total*/) {
    auto* e = static_cast<AudioEngine*>(user);
    int frames = (additional + 7) / 8;
    while (frames > 0) {  // whole 10 ms blocks; SDL queues any extra
      e->mixer_.render(e->device_buf_.data(), kBlock);
      SDL_PutAudioStreamData(stream, e->device_buf_.data(), kBlock * 8);
      frames -= kBlock;
    }
  }
};
#endif

bool AudioEngine::open_device(std::string& error) {
#ifdef KINEX_AUDIO_SDL
  if (device_) return true;
  SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "480");
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    error = std::string("SDL audio: ") + SDL_GetError();
    return false;
  }
  device_buf_.assign(std::size_t(kBlock) * 2, 0.0f);
  const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, kRate};
  SDL_AudioStream* s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &DeviceAccess::feed, this);
  if (!s) {
    error = std::string("SDL audio device: ") + SDL_GetError();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return false;
  }
  decoder_stop_ = false;
  decoder_ = std::thread([this] { decoder_loop(); });
  device_ = s;
  SDL_ResumeAudioStreamDevice(s);
  Log::info("audio: output {} Hz stereo, 10 ms blocks ({})", kRate, SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
  return true;
#else
  error = "this build has no SDL3 audio output";
  return false;
#endif
}

void AudioEngine::close_device() {
#ifdef KINEX_AUDIO_SDL
  if (device_) {
    SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(device_));
    device_ = nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
  }
#endif
  if (decoder_.joinable()) {
    decoder_stop_ = true;
    decoder_.join();
  }
}

void AudioEngine::decoder_loop() {
  std::vector<std::shared_ptr<Stream>> list;
  while (!decoder_stop_) {
    {
      std::lock_guard<std::mutex> lock(streams_mu_);
      list = streams_;
    }
    for (auto& s : list) s->pump();
    list.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

void AudioEngine::pump_streams_inline() {
  std::lock_guard<std::mutex> lock(streams_mu_);
  for (auto& s : streams_) s->pump();
}

void AudioEngine::render(float* out, int frames) {
  flush_backlog();
  int done = 0;
  while (done < frames) {
    const int n = std::min(kBlock, frames - done);
    if (!decoder_.joinable()) pump_streams_inline();
    mixer_.render(out + std::size_t(done) * 2, n);
    done += n;
  }
}

void AudioEngine::advance(double seconds) {
  if (device_ || !(seconds > 0)) return;
  advance_carry_ += std::min(seconds, 10.0) * kRate;
  int frames = int(advance_carry_);
  advance_carry_ -= frames;
  while (frames > 0) {
    const int n = std::min(kBlock, frames);
    render(scratch_.data(), n);
    frames -= n;
  }
  poll();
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
  while (mixer_.receive(e)) {
    if (e.slot >= slots_.size()) continue;
    GVoice& g = slots_[e.slot];
    if (!g.used || g.id != e.id) continue;
    SoundEnded s;
    s.voice = g.id;
    s.entity = g.play.entity;
    s.clip = g.modal ? "modal:impact" : g.play.clip;
    s.reason = !g.stop_reason.empty() ? g.stop_reason : e.kind == Event::Ended ? "ended" : "stopped";
    ended_.push_back(std::move(s));
    if (g.stream) {
      std::lock_guard<std::mutex> lock(streams_mu_);
      std::erase(streams_, g.stream);
    }
    g = GVoice{};
  }
  if (ended_.size() > 4096) ended_.erase(ended_.begin(), ended_.begin() + std::ptrdiff_t(ended_.size() - 4096));
}

std::vector<SoundEnded> AudioEngine::take_ended() {
  poll();
  std::vector<SoundEnded> out;
  out.swap(ended_);
  return out;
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

void AudioEngine::send_update(int slot, bool force) {
  GVoice& g = slots_[std::size_t(slot)];
  if (!g.used || g.stopping) return;
  const VoiceParams p = compute(g);
  if (g.play.spatial) {
    const float dx = g.play.pos.x - listener_.x, dy = g.play.pos.y - listener_.y;
    g.distance = std::sqrt(dx * dx + dy * dy);
  }
  if (!force && !differs(p, g.sent)) return;
  Command c;
  c.kind = Command::Update;
  c.slot = std::uint16_t(slot);
  c.id = g.id;
  c.bus = std::uint8_t(std::max(0, bus_index(g.play.bus)));
  c.p = p;
  if (send_command(c, false)) g.sent = p;
}

// ---- Voices --------------------------------------------------------------------

std::shared_ptr<const Clip> AudioEngine::get_clip(const std::string& path, std::string& code, std::string& error) {
  auto it = clips_.find(path);
  if (it != clips_.end()) return it->second;
  if (root_.empty()) {
    code = "NoProjectRoot";
    error = "no project folder: clips cannot be loaded";
    return nullptr;
  }
  fs::path full;
  if (!resolve_inside(root_, path, full, error)) {
    code = "InvalidParams";
    error = "clip '" + path + "': " + error;
    return nullptr;
  }
  std::error_code ec;
  if (!fs::is_regular_file(full, ec)) {
    code = "NotFound";
    error = "clip '" + path + "' not found";
    return nullptr;
  }
  auto clip = std::make_shared<Clip>();
  if (!load_clip(full, path, *clip, error)) {
    code = "BadAudio";
    error = "clip '" + path + "': " + error;
    return nullptr;
  }
  // Bounded cache: drop clips no voice uses once decoded audio passes 512 MB.
  std::size_t bytes = 0;
  for (const auto& [k, c] : clips_) bytes += (c->left.size() + c->right.size()) * sizeof(float);
  if (bytes > (std::size_t{512} << 20))
    for (auto i = clips_.begin(); i != clips_.end();) i = i->second.use_count() == 1 ? clips_.erase(i) : std::next(i);
  clips_[path] = clip;
  return clip;
}

void AudioEngine::add_clip(const std::string& path, const Pcm& pcm) {
  Pcm clean = pcm;
  for (float& v : clean.samples) v = std::isfinite(v) ? std::clamp(v, -16.0f, 16.0f) : 0.0f;
  const Pcm e = to_engine_rate(clean);
  auto clip = std::make_shared<Clip>();
  clip->path = path;
  clip->source_rate = pcm.rate;
  clip->frames = std::min(e.frames(), kMaxClipFrames);
  clip->stereo = e.channels == 2;
  clip->left.resize(clip->frames);
  if (clip->stereo) clip->right.resize(clip->frames);
  for (std::size_t i = 0; i < clip->frames; ++i) {
    clip->left[i] = e.samples[i * std::size_t(e.channels)];
    if (clip->stereo) clip->right[i] = e.samples[i * 2 + 1];
  }
  clips_[path] = std::move(clip);
}

int AudioEngine::find_slot(int priority, std::string& code, std::string& error) {
  int live = 0, victim = -1;
  for (int i = 0; i < int(slots_.size()); ++i) {
    const GVoice& g = slots_[std::size_t(i)];
    if (!g.used || g.stopping) continue;
    ++live;
    if (victim < 0) {
      victim = i;
      continue;
    }
    const GVoice& v = slots_[std::size_t(victim)];
    if (g.play.priority < v.play.priority || (g.play.priority == v.play.priority && g.order < v.order)) victim = i;
  }
  if (live >= max_voices_) {
    if (victim < 0 || slots_[std::size_t(victim)].play.priority > priority) {
      code = "VoiceLimit";
      error = "all " + std::to_string(max_voices_) + " voices are busy with higher priority sounds";
      return -1;
    }
    slots_[std::size_t(victim)].stop_reason = "stolen";
    stop(slots_[std::size_t(victim)].id, 0.01f);
  }
  for (int i = 0; i < int(slots_.size()); ++i)
    if (!slots_[std::size_t(i)].used) return i;
  code = "VoiceLimit";
  error = "no free voice (stopped voices are still fading out)";
  return -1;
}

bool AudioEngine::start_voice(GVoice&& g, std::uint32_t& voice, std::string& code, std::string& error) {
  poll();
  const int slot = find_slot(g.play.priority, code, error);
  if (slot < 0) return false;
  g.used = true;
  g.id = next_id_++;
  if (next_id_ == 0) next_id_ = 1;
  g.order = next_order_++;
  g.started = time();
  if (g.play.spatial && !g.play.has_pos) {
    auto it = entity_pos_.find(g.play.entity);
    if (it != entity_pos_.end()) g.play.pos = it->second;
  }
  GVoice& s = slots_[std::size_t(slot)] = std::move(g);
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
  s.sent = c.p;
  if (s.stream) {
    s.stream->pump();  // the first seconds are ready before the voice starts
    std::lock_guard<std::mutex> lock(streams_mu_);
    streams_.push_back(s.stream);
  }
  send_command(c, true);
  voice = s.id;
  return true;
}

bool AudioEngine::play(const AudioPlay& in, std::uint32_t& voice, std::string& code, std::string& error) {
  AudioPlay p = in;
  code = "InvalidParams";
  if (p.clip.empty()) {
    error = "clip is empty";
    return false;
  }
  if (bus_index(p.bus) < 0) {
    error = "bus must be music, sfx or ui";
    return false;
  }
  if (!finite(p.volume) || !finite(p.pitch) || !finite(p.min_distance) || !finite(p.max_distance) ||
      !finite(p.pos.x) || !finite(p.pos.y)) {
    error = "numbers must be finite";
    return false;
  }
  p.volume = std::clamp(p.volume, 0.0f, 4.0f);
  p.pitch = std::clamp(p.pitch, 0.05f, 8.0f);
  p.min_distance = std::clamp(p.min_distance, 0.0f, 1e5f);
  p.max_distance = std::clamp(p.max_distance, p.min_distance + 1e-3f, 1e5f + 1.0f);
  p.priority = std::clamp(p.priority, 0, 255);
  GVoice g;
  g.play = p;
  if (p.stream) {
    if (root_.empty()) {
      code = "NoProjectRoot";
      error = "no project folder: clips cannot be loaded";
      return false;
    }
    fs::path full;
    if (!resolve_inside(root_, p.clip, full, error)) {
      error = "clip '" + p.clip + "': " + error;
      return false;
    }
    std::vector<std::uint8_t> bytes;
    std::error_code ec;
    if (!fs::is_regular_file(full, ec) || !read_file(full, bytes, error)) {
      code = "NotFound";
      error = "clip '" + p.clip + "' not found";
      return false;
    }
    if (bytes.size() >= 4 && std::equal(bytes.begin(), bytes.begin() + 4, "OggS")) {
      g.stream = Stream::open(std::move(bytes), p.clip, p.loop, error);
      if (!g.stream) {
        code = "BadAudio";
        error = "clip '" + p.clip + "': " + error;
        return false;
      }
    } else {
      g.play.stream = false;  // WAV: decoded whole, it is already PCM
    }
  }
  if (!g.stream) {
    g.clip = get_clip(p.clip, code, error);
    if (!g.clip) return false;
  }
  return start_voice(std::move(g), voice, code, error);
}

ModalSpec AudioEngine::impact_voice(float sound_speed, float loss_factor, float size, float impulse) {
  // D3 Physics impactVoice: free bar of length `size`, thickness size / 10:
  // f1 = 0.1028 c / size, then the free-free ratios; decay = pi f loss.
  static constexpr float kRatios[kModes] = {1.0f, 2.756f, 5.404f, 8.933f};
  ModalSpec m;
  const float c = sound_speed > 0 && finite(sound_speed) ? sound_speed : 3000.0f;
  const float loss = loss_factor > 0 && finite(loss_factor) ? loss_factor : 0.01f;
  const float s = std::clamp(finite(size) && size > 0 ? size : 0.5f, 0.02f, 50.0f);
  const float amp = std::clamp(0.08f * (finite(impulse) ? impulse : 0.0f), 0.0f, 0.9f);
  const float f1 = 0.1028f * c / s;
  for (int i = 0; i < kModes; ++i) {
    m.freq[i] = f1 * kRatios[i];
    m.decay[i] = std::max(3.0f, kPi * m.freq[i] * loss);
    m.gain[i] = m.freq[i] < 0.45f * kRate ? amp / float(i + 1) : 0.0f;
  }
  return m;
}

bool AudioEngine::play_modal(const ModalSpec& m, vec2 pos, float volume, int priority, std::uint32_t& voice) {
  GVoice g;
  g.modal = true;
  g.modal_spec = m;
  g.play.clip = "modal:impact";
  g.play.spatial = true;
  g.play.has_pos = true;
  g.play.pos = pos;
  g.play.volume = std::clamp(finite(volume) ? volume : 0.0f, 0.0f, 4.0f);
  g.play.priority = std::clamp(priority, 0, 255);
  std::string code, error;
  return start_voice(std::move(g), voice, code, error);
}

AudioEngine::GVoice* AudioEngine::by_id(std::uint32_t id, int* slot) {
  for (int i = 0; i < int(slots_.size()); ++i)
    if (slots_[std::size_t(i)].used && slots_[std::size_t(i)].id == id) {
      if (slot) *slot = i;
      return &slots_[std::size_t(i)];
    }
  return nullptr;
}

bool AudioEngine::stop(std::uint32_t voice, float fade_s) {
  int slot = 0;
  GVoice* g = by_id(voice, &slot);
  if (!g) return false;
  if (g->stopping) return true;
  g->stopping = true;
  if (g->stop_reason.empty()) g->stop_reason = "stopped";
  Command c;
  c.kind = Command::Stop;
  c.slot = std::uint16_t(slot);
  c.id = voice;
  c.value = finite(fade_s) ? std::clamp(fade_s, 0.0f, 30.0f) : 0.0f;
  send_command(c, true);
  return true;
}

int AudioEngine::stop_entity(EntityId entity, float fade_s) {
  int n = 0;
  for (GVoice& g : slots_)
    if (g.used && !g.stopping && g.play.entity == entity && stop(g.id, fade_s)) ++n;
  return n;
}

int AudioEngine::stop_all(float fade_s) {
  int n = 0;
  for (GVoice& g : slots_)
    if (g.used && !g.stopping && stop(g.id, fade_s)) ++n;
  return n;
}

bool AudioEngine::set_volume(std::uint32_t voice, float volume) {
  int slot = 0;
  GVoice* g = by_id(voice, &slot);
  if (!g || !finite(volume)) return false;
  g->play.volume = std::clamp(volume, 0.0f, 4.0f);
  send_update(slot, true);
  return true;
}

bool AudioEngine::set_pitch(std::uint32_t voice, float pitch) {
  int slot = 0;
  GVoice* g = by_id(voice, &slot);
  if (!g || !finite(pitch)) return false;
  g->play.pitch = std::clamp(pitch, 0.05f, 8.0f);
  send_update(slot, true);
  return true;
}

bool AudioEngine::set_bus_volume(const std::string& bus, float volume) {
  if (!finite(volume)) return false;
  const float v = std::clamp(volume, 0.0f, 4.0f);
  Command c;
  c.value = v;
  if (bus == "master") {
    c.kind = Command::SetMaster;
    bus_volume_[0] = v;
  } else {
    const int b = bus_index(bus);
    if (b < 0) return false;
    c.kind = Command::SetBus;
    c.bus = std::uint8_t(b);
    bus_volume_[b + 1] = v;
  }
  return send_command(c, true);
}

float AudioEngine::bus_volume(const std::string& bus) const {
  if (bus == "master") return bus_volume_[0];
  const int b = bus_index(bus);
  return b < 0 ? 0.0f : bus_volume_[b + 1];
}

void AudioEngine::apply_preset(const std::string& name) {
  const RoomPreset* p = find_preset(name);
  if (!p) return;
  auto it = preset_cache_.find(name);
  if (it == preset_cache_.end())
    it = preset_cache_.emplace(name, mixer_.reverb().design(p->rt60, p->mean_free_path, air_.speed_of_sound())).first;
  mixer_.reverb().publish(it->second);
}

bool AudioEngine::set_reverb(const std::string& preset, float wet) {
  if (!find_preset(preset) || !finite(wet)) return false;
  global_preset_ = preset;
  global_wet_ = std::clamp(wet, 0.0f, 2.0f);
  if (!zone_active_ && (active_preset_ != global_preset_ || active_wet_ != global_wet_)) {
    if (active_preset_ != global_preset_ && global_preset_ != "none") apply_preset(global_preset_);
    active_preset_ = global_preset_;
    active_wet_ = global_wet_;
    for (int i = 0; i < int(slots_.size()); ++i) send_update(i, false);
  }
  return true;
}

std::vector<AudioVoiceInfo> AudioEngine::voices() const {
  std::vector<AudioVoiceInfo> out;
  const double now = time();
  for (const GVoice& g : slots_) {
    if (!g.used) continue;
    AudioVoiceInfo v;
    v.id = g.id;
    v.clip = g.play.clip;
    v.bus = g.play.bus;
    v.entity = g.play.entity;
    v.volume = g.play.volume;
    v.pitch = g.play.pitch;
    v.loop = g.play.loop;
    v.spatial = g.play.spatial;
    v.stream = g.stream != nullptr;
    v.stopping = g.stopping;
    v.modal = g.modal;
    v.pos = g.play.pos;
    v.distance = g.distance;
    v.priority = g.play.priority;
    v.age = std::max(0.0, now - g.started);
    out.push_back(std::move(v));
  }
  std::sort(out.begin(), out.end(), [](const AudioVoiceInfo& a, const AudioVoiceInfo& b) { return a.id < b.id; });
  return out;
}

AudioEngine::Stats AudioEngine::stats() const {
  Stats s;
  for (const GVoice& g : slots_) s.voices += g.used ? 1 : 0;
  s.audible_slots = mixer_.active_voices();
  s.load = mixer_.load();
  s.dropped_commands = dropped_;
  s.contact_sounds = contact_count_;
  for (const auto& [k, c] : clips_) s.clip_bytes += (c->left.size() + c->right.size()) * sizeof(float);
  return s;
}

// ---- Physics -------------------------------------------------------------------

void AudioEngine::on_contact_sound(const ContactSound& c) {
  ++contact_count_;
  if (c.kind != ContactSound::Impact || !finite(c.impulse) || !finite(c.pos.x) || !finite(c.pos.y)) return;
  if (contacts_this_step_ >= kMaxContactSoundsPerStep) return;
  bool played = false;
  for (const EntityId id : {c.a, c.b}) {
    auto it = impact_sources_.find(id);
    if (it == impact_sources_.end() || it->second.clip.empty()) continue;
    const AudioSource& s = it->second;
    const float scale = std::clamp(c.impulse / std::max(1e-3f, s.impact_impulse), 0.0f, 1.0f);
    if (scale * s.volume < 0.01f) continue;
    AudioPlay p = play_of(s);
    p.volume = s.volume * scale;
    p.loop = false;
    p.stream = false;
    p.has_pos = true;
    p.pos = c.pos;
    p.entity = id;
    std::uint32_t voice = 0;
    std::string code, error;
    if (play(p, voice, code, error)) {
      played = true;
      ++contacts_this_step_;
    }
  }
  if (!played && physics_sounds_ && c.impulse >= 0.02f) {
    const float speed = c.sound_speed_a > 0 && c.sound_speed_b > 0 ? 0.5f * (c.sound_speed_a + c.sound_speed_b)
                                                                    : std::max(c.sound_speed_a, c.sound_speed_b);
    const float loss = c.loss_a > 0 && c.loss_b > 0 ? 0.5f * (c.loss_a + c.loss_b) : std::max(c.loss_a, c.loss_b);
    const float size = std::max(0.02f, std::min(c.size_a > 0 ? c.size_a : 0.5f, c.size_b > 0 ? c.size_b : 0.5f));
    std::uint32_t voice = 0;
    if (play_modal(impact_voice(speed, loss, size, c.impulse), c.pos, 1.0f, 64, voice)) ++contacts_this_step_;
  }
}

// ---- Scene ---------------------------------------------------------------------

void AudioEngine::update(const Scene& scene) {
  poll();
  contacts_this_step_ = 0;

  // Listener: AudioListener entity, else the first camera, else the explicit default.
  const vec2 old_listener = listener_;
  const bool old_delay = propagation_delay_;
  const float old_depth = pan_depth_;
  bool found = false;
  for (const auto& [id, e] : scene.entities())
    if (e.audio_listener) {
      listener_ = scene.world_transform(id).pos;
      propagation_delay_ = e.audio_listener->propagation_delay;
      physics_sounds_ = e.audio_listener->physics_sounds;
      pan_depth_ = std::max(0.01f, e.audio_listener->pan_depth);
      found = true;
      break;
    }
  if (!found) {
    listener_ = listener_default_;
    propagation_delay_ = true;
    physics_sounds_ = false;
    pan_depth_ = 2.0f;
    for (const auto& [id, e] : scene.entities())
      if (e.camera) {
        listener_ = scene.world_transform(id).pos;
        break;
      }
  }
  if (!finite(listener_.x) || !finite(listener_.y)) listener_ = {};

  // Reverb zone around the listener: the smallest containing box wins.
  const AudioZone* zone = nullptr;
  float zone_area = 0;
  for (const auto& [id, e] : scene.entities()) {
    if (!e.audio_zone) continue;
    const Transform2D w = scene.world_transform(id);
    const float hx = std::fabs(e.audio_zone->half.x * w.scale.x), hy = std::fabs(e.audio_zone->half.y * w.scale.y);
    if (std::fabs(listener_.x - w.pos.x) > hx || std::fabs(listener_.y - w.pos.y) > hy) continue;
    const float area = hx * hy;
    if (!zone || area < zone_area) {
      zone = &*e.audio_zone;
      zone_area = area;
    }
  }
  zone_active_ = zone != nullptr;
  const std::string want = zone ? preset_name(zone->preset) : global_preset_;
  const float want_wet = zone ? zone->wet : global_wet_;
  bool force = listener_.x != old_listener.x || listener_.y != old_listener.y || old_delay != propagation_delay_ ||
               old_depth != pan_depth_;
  if (want != active_preset_ || want_wet != active_wet_) {
    if (want != active_preset_ && want != "none") apply_preset(want);
    active_preset_ = want;
    active_wet_ = want_wet;
    force = true;
  }

  // AudioSource components.
  entity_pos_.clear();
  impact_sources_.clear();
  for (const auto& [id, e] : scene.entities()) {
    if (!e.audio_source) continue;
    entity_pos_[id] = scene.world_transform(id).pos;
    if (e.audio_source->impact) impact_sources_[id] = *e.audio_source;
  }
  wants_contacts_ = physics_sounds_ || !impact_sources_.empty();
  for (auto it = sources_.begin(); it != sources_.end();) {
    const Entity* e = scene.find(it->first);
    if (!e || !e->audio_source || e->audio_source->impact || !e->audio_source->autoplay) {
      if (it->second.voice) stop(it->second.voice, 0.05f);
      it = sources_.erase(it);
    } else {
      ++it;
    }
  }
  for (const auto& [id, e] : scene.entities()) {
    if (!e.audio_source || e.audio_source->impact || !e.audio_source->autoplay) continue;
    const AudioSource& s = *e.audio_source;
    SourceState& st = sources_[id];
    if (st.started && st.clip != s.clip) {  // clip changed: start over
      if (st.voice) stop(st.voice, 0.05f);
      st = SourceState{};
    }
    GVoice* live = st.voice ? by_id(st.voice) : nullptr;
    if (!st.started) {
      st.started = true;
      st.clip = s.clip;
      if (s.clip.empty()) continue;
      AudioPlay p = play_of(s);
      p.entity = id;
      std::string code, error;
      std::uint32_t voice = 0;
      if (play(p, voice, code, error)) st.voice = voice;
      else Log::warn("audio: entity {} '{}': {}", id, e.name, error);
    } else if (live && !live->stopping) {
      live->play.volume = std::clamp(s.volume, 0.0f, 4.0f);
      live->play.pitch = std::clamp(s.pitch, 0.05f, 8.0f);
      live->play.min_distance = std::max(0.0f, s.min_distance);
      live->play.max_distance = std::max(live->play.min_distance + 1e-3f, s.max_distance);
      live->play.spatial = s.spatial;
    }
  }

  // Voices that follow an entity.
  for (int i = 0; i < int(slots_.size()); ++i) {
    GVoice& g = slots_[std::size_t(i)];
    if (!g.used || g.stopping) continue;
    if (g.play.entity != kNoEntity && g.play.spatial && !g.play.has_pos) {
      const Entity* e = scene.find(g.play.entity);
      if (!e) {
        stop(g.id, 0.05f);
        continue;
      }
      auto pit = entity_pos_.find(g.play.entity);
      g.play.pos = pit != entity_pos_.end() ? pit->second : scene.world_transform(g.play.entity).pos;
    }
    send_update(i, force);
  }
  flush_backlog();
}

}  // namespace d3::audio
