// Kinex audio — sound data: decoded clips (WAV PCM16/24/32, float32/64, OGG Vorbis),
// a streaming sinc resampler to the 48 kHz engine rate, streamed OGG music, WAV writer.
//
// Clips are decoded and resampled once (game/loader thread) and then read-only, so
// voices at pitch 1 read them without any resampling on the audio thread.
// Streams decode progressively into a lock-free ring (one producer: the decoder
// thread or the offline renderer; one consumer: the audio thread).
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace d3::audio {

// Interleaved PCM as decoded from a file.
struct Pcm {
  int rate = 0;
  int channels = 0;
  std::vector<float> samples;  // interleaved, frames * channels
  std::size_t frames() const { return channels > 0 ? samples.size() / std::size_t(channels) : 0; }
};

// Limits of one decoded clip / file read.
inline constexpr std::size_t kMaxFileBytes = std::size_t{256} << 20;
inline constexpr std::size_t kMaxClipFrames = std::size_t{48000} * 60 * 10;  // 10 minutes at 48 kHz

bool decode_wav(const std::uint8_t* data, std::size_t size, Pcm& out, std::string& error);
bool decode_ogg(const std::uint8_t* data, std::size_t size, Pcm& out, std::string& error);
// By content (RIFF/WAVE or OggS), not by extension.
bool decode_audio(const std::uint8_t* data, std::size_t size, Pcm& out, std::string& error);
bool read_file(const std::filesystem::path& file, std::vector<std::uint8_t>& out, std::string& error);

// Streaming windowed-sinc resampler (D3 Sound kernels, anti-aliased when downsampling).
// Exact rate: output n reads input position n * in_rate / out_rate.
class Resampler {
 public:
  Resampler(int in_rate, int out_rate, int channels);
  void push(const float* interleaved, std::size_t frames);
  void finish() { finished_ = true; }
  // Appends every output frame computable so far (all of them after finish()).
  void pull(std::vector<float>& out_interleaved);
  bool passthrough() const { return in_rate_ == out_rate_; }

 private:
  int in_rate_, out_rate_, channels_;
  bool finished_ = false;
  std::vector<float> buf_;         // interleaved input, starting at input frame `offset_`
  std::uint64_t offset_ = 0;       // input frames dropped from the front of buf_
  std::uint64_t total_in_ = 0;     // input frames pushed
  std::uint64_t produced_ = 0;     // output frames made
};

// Converts to the engine rate (48 kHz); keeps mono or stereo (more channels: first two).
Pcm to_engine_rate(const Pcm& in);

// A decoded, engine-rate clip. Immutable once shared.
struct Clip {
  std::string path;               // project-relative, for listings
  bool stereo = false;
  std::size_t frames = 0;
  std::vector<float> left, right;  // right empty when mono
  int source_rate = 0;
  std::shared_ptr<void> native;    // a backend's own copy; left/right are then empty
  std::size_t native_bytes = 0;
  std::size_t bytes() const { return (left.size() + right.size()) * sizeof(float) + native_bytes; }
  double seconds() const;
};
bool load_clip(const std::filesystem::path& file, const std::string& display_path, Clip& out, std::string& error);

// Progressive OGG Vorbis decode into a ring of engine-rate stereo frames.
class Stream {
 public:
  static constexpr std::size_t kCapacity = 48000 * 2;  // 2 s of stereo frames
  static std::shared_ptr<Stream> open(std::vector<std::uint8_t> ogg_bytes, std::string display_path, bool loop,
                                      std::string& error);
  ~Stream();
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;

  // Producer (decoder thread / offline renderer): fill the ring as far as it allows.
  void pump();
  // Consumer (audio thread).
  std::uint64_t written() const { return written_.load(std::memory_order_acquire); }
  bool complete() const { return complete_.load(std::memory_order_acquire); }
  const float* ring() const { return ring_.data(); }
  // Oldest frame the consumer may still read; the producer will not overwrite it.
  void set_consumed(std::uint64_t frame) { consumed_.store(frame, std::memory_order_release); }
  const std::string& path() const { return path_; }

 private:
  Stream() = default;
  std::string path_;
  bool loop_ = false;
  std::vector<std::uint8_t> bytes_;
  void* vorbis_ = nullptr;  // stb_vorbis*
  int channels_ = 0;
  std::unique_ptr<Resampler> resampler_;
  std::vector<float> decoded_, pending_;  // producer scratch
  std::size_t pending_at_ = 0;
  bool eof_ = false;
  std::vector<float> ring_ = std::vector<float>(kCapacity * 2);
  std::atomic<std::uint64_t> written_{0}, consumed_{0};
  std::atomic<bool> complete_{false};
};

// 16-bit PCM (bits = 16) or 32-bit float (bits = 32) WAV of interleaved samples.
bool write_wav(const std::filesystem::path& file, const float* interleaved, std::size_t frames, int channels, int rate,
               int bits, std::string& error);

}  // namespace d3::audio
