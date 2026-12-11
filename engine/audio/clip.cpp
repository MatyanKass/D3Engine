// Sound data: decoders, resampler, clips, streams, WAV writer. See clip.h.
#include "audio/clip.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "audio/dsp.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"

namespace d3::audio {

namespace fs = std::filesystem;

namespace {

std::uint32_t u32(const std::uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24); }
std::uint16_t u16(const std::uint8_t* p) { return std::uint16_t(p[0] | (p[1] << 8)); }

}  // namespace

bool read_file(const fs::path& file, std::vector<std::uint8_t>& out, std::string& error) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec) {
    error = "cannot read file";
    return false;
  }
  if (size > kMaxFileBytes) {
    error = "file is larger than 256 MB";
    return false;
  }
  std::ifstream f(file, std::ios::binary);
  if (!f) {
    error = "cannot open file";
    return false;
  }
  out.resize(std::size_t(size));
  if (size > 0 && !f.read(reinterpret_cast<char*>(out.data()), std::streamsize(size))) {
    error = "cannot read file";
    return false;
  }
  return true;
}

bool decode_wav(const std::uint8_t* d, std::size_t size, Pcm& out, std::string& error) {
  if (size < 12 || std::memcmp(d, "RIFF", 4) != 0 || std::memcmp(d + 8, "WAVE", 4) != 0) {
    error = "not a RIFF/WAVE file";
    return false;
  }
  int format = 0, channels = 0, bits = 0, block = 0;
  std::uint32_t rate = 0;
  const std::uint8_t* data = nullptr;
  std::size_t data_size = 0;
  std::size_t at = 12;
  while (at + 8 <= size) {
    const std::uint8_t* chunk = d + at;
    const std::uint32_t len = u32(chunk + 4);
    const std::size_t body = at + 8;
    const std::size_t avail = size - body;
    if (std::memcmp(chunk, "fmt ", 4) == 0) {
      if (len < 16 || avail < 16) {
        error = "broken fmt chunk";
        return false;
      }
      format = u16(d + body);
      channels = u16(d + body + 2);
      rate = u32(d + body + 4);
      block = u16(d + body + 12);
      bits = u16(d + body + 14);
      if (format == 0xFFFE && len >= 40 && avail >= 40) format = u16(d + body + 24);  // extensible: sub-format
    } else if (std::memcmp(chunk, "data", 4) == 0) {
      data = d + body;
      data_size = std::min<std::size_t>(len, avail);  // a truncated file keeps what it has
      break;
    }
    const std::size_t step = std::size_t(len) + (len & 1u);
    if (step > avail) break;
    at = body + step;
  }
  if (!data) {
    error = "no data chunk";
    return false;
  }
  const bool pcm = format == 1, flt = format == 3;
  if (!(pcm && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(flt && (bits == 32 || bits == 64))) {
    error = "unsupported WAV encoding (format " + std::to_string(format) + ", " + std::to_string(bits) +
            " bit); use PCM 8/16/24/32 or float 32/64";
    return false;
  }
  if (channels < 1 || channels > 32 || rate < 1000 || rate > 768000 || block != channels * (bits / 8)) {
    error = "invalid WAV format fields";
    return false;
  }
  std::size_t frames = data_size / std::size_t(block);
  if (frames > kMaxClipFrames * 16) {
    error = "WAV too long";
    return false;
  }
  out.rate = int(rate);
  out.channels = channels;
  out.samples.resize(frames * std::size_t(channels));
  const int bytes = bits / 8;
  for (std::size_t i = 0; i < frames * std::size_t(channels); ++i) {
    const std::uint8_t* p = data + i * std::size_t(bytes);
    float v = 0;
    if (pcm) {
      switch (bits) {
        case 8: v = (int(p[0]) - 128) / 128.0f; break;
        case 16: v = float(std::int16_t(u16(p))) / 32768.0f; break;
        case 24: {
          std::int32_t s = std::int32_t(p[0] | (p[1] << 8) | (p[2] << 16));
          if (s & 0x800000) s -= 0x1000000;
          v = float(s) / 8388608.0f;
          break;
        }
        default: v = float(double(std::int32_t(u32(p))) / 2147483648.0); break;
      }
    } else if (bits == 32) {
      std::memcpy(&v, p, 4);
    } else {
      double dv;
      std::memcpy(&dv, p, 8);
      v = float(dv);
    }
    out.samples[i] = std::isfinite(v) ? std::clamp(v, -16.0f, 16.0f) : 0.0f;
  }
  return true;
}

bool decode_ogg(const std::uint8_t* d, std::size_t size, Pcm& out, std::string& error) {
  if (size > std::size_t(INT32_MAX)) {
    error = "file too large";
    return false;
  }
  int err = 0;
  stb_vorbis* v = stb_vorbis_open_memory(d, int(size), &err, nullptr);
  if (!v) {
    error = "not a valid Ogg Vorbis stream (stb_vorbis error " + std::to_string(err) + ")";
    return false;
  }
  const stb_vorbis_info info = stb_vorbis_get_info(v);
  if (info.channels < 1 || info.channels > 8 || info.sample_rate < 1000 || info.sample_rate > 384000) {
    stb_vorbis_close(v);
    error = "unsupported Ogg Vorbis format";
    return false;
  }
  out.rate = int(info.sample_rate);
  out.channels = info.channels;
  out.samples.clear();
  std::vector<float> buf(4096 * std::size_t(info.channels));
  for (;;) {
    const int n = stb_vorbis_get_samples_float_interleaved(v, info.channels, buf.data(), int(buf.size()));
    if (n <= 0) break;
    out.samples.insert(out.samples.end(), buf.begin(), buf.begin() + std::ptrdiff_t(n) * info.channels);
    if (out.frames() > kMaxClipFrames * 8) {
      stb_vorbis_close(v);
      error = "Ogg Vorbis stream too long to load as a clip (stream it instead)";
      return false;
    }
  }
  stb_vorbis_close(v);
  for (float& s : out.samples) s = std::isfinite(s) ? std::clamp(s, -16.0f, 16.0f) : 0.0f;
  return true;
}

bool decode_audio(const std::uint8_t* d, std::size_t size, Pcm& out, std::string& error) {
  if (size >= 4 && std::memcmp(d, "RIFF", 4) == 0) return decode_wav(d, size, out, error);
  if (size >= 4 && std::memcmp(d, "OggS", 4) == 0) return decode_ogg(d, size, out, error);
  error = "unknown audio format (WAV or Ogg Vorbis expected)";
  return false;
}

// ---- Resampler -----------------------------------------------------------------

Resampler::Resampler(int in_rate, int out_rate, int channels)
    : in_rate_(std::max(1, in_rate)), out_rate_(std::max(1, out_rate)), channels_(std::max(1, channels)) {
  sinc::init();
}

void Resampler::push(const float* x, std::size_t frames) {
  buf_.insert(buf_.end(), x, x + frames * std::size_t(channels_));
  total_in_ += frames;
}

void Resampler::pull(std::vector<float>& out) {
  const int ch = channels_;
  if (passthrough()) {
    out.insert(out.end(), buf_.begin(), buf_.end());
    offset_ += buf_.size() / std::size_t(ch);
    produced_ = offset_;
    buf_.clear();
    return;
  }
  const double ratio = double(in_rate_) / out_rate_;
  const float* bank = sinc::bank(ratio);
  // Output frames whose source position lies before the end of the input.
  const std::uint64_t total_out = (total_in_ * std::uint64_t(out_rate_) + std::uint64_t(in_rate_) - 1) / in_rate_;
  for (;;) {
    if (finished_ ? produced_ >= total_out : false) break;
    const std::uint64_t num = produced_ * std::uint64_t(in_rate_);
    const std::uint64_t base = num / std::uint64_t(out_rate_);
    const double frac = double(num % std::uint64_t(out_rate_)) / out_rate_;
    if (!finished_ && base + sinc::kTaps / 2 + 2 >= total_in_) break;
    // Offline quality: interpolate linearly between the two neighbouring kernel phases
    // (phase kPhases is phase 0 one input sample later).
    const double pos = frac * sinc::kPhases;
    const int p0 = std::clamp(int(pos), 0, sinc::kPhases - 1);
    const double blend = pos - p0;
    const float* k0 = bank + std::size_t(p0) * sinc::kTaps;
    const bool wrap = p0 + 1 == sinc::kPhases;
    const float* k1 = bank + std::size_t(wrap ? 0 : p0 + 1) * sinc::kTaps;
    const std::int64_t base1 = std::int64_t(base) + (wrap ? 1 : 0);
    auto at = [&](std::int64_t n, int c) {
      if (n < std::int64_t(offset_) || n >= std::int64_t(total_in_)) return 0.0;
      return double(buf_[std::size_t(n - std::int64_t(offset_)) * std::size_t(ch) + std::size_t(c)]);
    };
    for (int c = 0; c < ch; ++c) {
      double y0 = 0, y1 = 0;
      for (int t = 0; t < sinc::kTaps; ++t) {
        y0 += at(std::int64_t(base) - sinc::kLeft + t, c) * k0[t];
        y1 += at(base1 - sinc::kLeft + t, c) * k1[t];
      }
      out.push_back(float(y0 + (y1 - y0) * blend));
    }
    ++produced_;
  }
  // Drop input nobody will read again.
  const std::uint64_t next_base = produced_ * std::uint64_t(in_rate_) / std::uint64_t(out_rate_);
  const std::uint64_t keep_from = next_base > std::uint64_t(sinc::kLeft + 1) ? next_base - sinc::kLeft - 1 : 0;
  if (keep_from > offset_ + 65536) {
    const std::size_t drop = std::size_t(keep_from - offset_);
    buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(drop * std::size_t(ch)));
    offset_ = keep_from;
  }
}

Pcm to_engine_rate(const Pcm& in) {
  Pcm src;
  src.rate = in.rate;
  src.channels = std::min(in.channels, 2);
  if (in.channels <= 2) {
    src.samples = in.samples;
  } else {
    const std::size_t frames = in.frames();
    src.samples.resize(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
      src.samples[i * 2] = in.samples[i * std::size_t(in.channels)];
      src.samples[i * 2 + 1] = in.samples[i * std::size_t(in.channels) + 1];
    }
  }
  if (src.rate == kRate) return src;
  Pcm out;
  out.rate = kRate;
  out.channels = src.channels;
  Resampler r(src.rate, kRate, src.channels);
  r.push(src.samples.data(), src.frames());
  r.finish();
  out.samples.reserve(std::size_t(double(src.frames()) * kRate / src.rate + 8) * std::size_t(src.channels));
  r.pull(out.samples);
  return out;
}

double Clip::seconds() const { return double(frames) / kRate; }

bool load_clip(const fs::path& file, const std::string& display_path, Clip& out, std::string& error) {
  std::vector<std::uint8_t> bytes;
  if (!read_file(file, bytes, error)) return false;
  Pcm pcm;
  if (!decode_audio(bytes.data(), bytes.size(), pcm, error)) return false;
  Pcm e = to_engine_rate(pcm);
  if (e.frames() > kMaxClipFrames) {
    error = "clip longer than 10 minutes (stream it instead)";
    return false;
  }
  out.path = display_path;
  out.source_rate = pcm.rate;
  out.frames = e.frames();
  out.stereo = e.channels == 2;
  out.left.resize(out.frames);
  if (out.stereo) out.right.resize(out.frames);
  for (std::size_t i = 0; i < out.frames; ++i) {
    out.left[i] = e.samples[i * std::size_t(e.channels)];
    if (out.stereo) out.right[i] = e.samples[i * 2 + 1];
  }
  return true;
}

// ---- Stream --------------------------------------------------------------------

std::shared_ptr<Stream> Stream::open(std::vector<std::uint8_t> bytes, std::string display_path, bool loop,
                                     std::string& error) {
  if (bytes.size() < 4 || std::memcmp(bytes.data(), "OggS", 4) != 0) {
    error = "only Ogg Vorbis files can be streamed";
    return nullptr;
  }
  if (bytes.size() > std::size_t(INT32_MAX)) {
    error = "file too large";
    return nullptr;
  }
  std::shared_ptr<Stream> s(new Stream());
  s->bytes_ = std::move(bytes);
  s->path_ = std::move(display_path);
  s->loop_ = loop;
  int err = 0;
  stb_vorbis* v = stb_vorbis_open_memory(s->bytes_.data(), int(s->bytes_.size()), &err, nullptr);
  if (!v) {
    error = "not a valid Ogg Vorbis stream (stb_vorbis error " + std::to_string(err) + ")";
    return nullptr;
  }
  const stb_vorbis_info info = stb_vorbis_get_info(v);
  if (info.channels < 1 || info.channels > 8 || info.sample_rate < 1000 || info.sample_rate > 384000) {
    stb_vorbis_close(v);
    error = "unsupported Ogg Vorbis format";
    return nullptr;
  }
  s->vorbis_ = v;
  s->channels_ = info.channels;
  s->resampler_ = std::make_unique<Resampler>(int(info.sample_rate), kRate, 2);
  s->decoded_.resize(2048 * std::size_t(info.channels));
  return s;
}

Stream::~Stream() {
  if (vorbis_) stb_vorbis_close(static_cast<stb_vorbis*>(vorbis_));
}

void Stream::pump() {
  if (complete()) return;
  auto* v = static_cast<stb_vorbis*>(vorbis_);
  std::uint64_t w = written_.load(std::memory_order_relaxed);
  for (int guard = 0; guard < 64; ++guard) {
    // Move resampled frames into the ring while it has room.
    const std::uint64_t used = w - consumed_.load(std::memory_order_acquire);
    std::size_t room = used >= kCapacity - 256 ? 0 : std::size_t(kCapacity - 256 - used);
    const std::size_t have = (pending_.size() - pending_at_) / 2;
    const std::size_t n = std::min(room, have);
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t slot = std::size_t((w + i) % kCapacity) * 2;
      ring_[slot] = pending_[pending_at_ + i * 2];
      ring_[slot + 1] = pending_[pending_at_ + i * 2 + 1];
    }
    pending_at_ += n * 2;
    w += n;
    written_.store(w, std::memory_order_release);
    if (pending_at_ >= pending_.size()) {
      pending_.clear();
      pending_at_ = 0;
    }
    if (n < have) return;  // ring full
    if (eof_) {
      complete_.store(true, std::memory_order_release);
      return;
    }
    // Decode the next chunk.
    const int frames = stb_vorbis_get_samples_float_interleaved(v, channels_, decoded_.data(), int(decoded_.size()));
    if (frames <= 0) {
      if (loop_) {
        stb_vorbis_seek_start(v);
        const int again =
            stb_vorbis_get_samples_float_interleaved(v, channels_, decoded_.data(), int(decoded_.size()));
        if (again <= 0) {  // empty stream: nothing to loop
          eof_ = true;
          resampler_->finish();
          resampler_->pull(pending_);
          continue;
        }
        // The resampler runs on across the loop point (gapless).
        std::vector<float> st(std::size_t(again) * 2);
        for (int i = 0; i < again; ++i) {
          const float l = decoded_[std::size_t(i) * std::size_t(channels_)];
          const float r = channels_ > 1 ? decoded_[std::size_t(i) * std::size_t(channels_) + 1] : l;
          st[std::size_t(i) * 2] = std::isfinite(l) ? l : 0.0f;
          st[std::size_t(i) * 2 + 1] = std::isfinite(r) ? r : 0.0f;
        }
        resampler_->push(st.data(), std::size_t(again));
        resampler_->pull(pending_);
        continue;
      }
      eof_ = true;
      resampler_->finish();
      resampler_->pull(pending_);
      continue;
    }
    std::vector<float> st(std::size_t(frames) * 2);
    for (int i = 0; i < frames; ++i) {
      const float l = decoded_[std::size_t(i) * std::size_t(channels_)];
      const float r = channels_ > 1 ? decoded_[std::size_t(i) * std::size_t(channels_) + 1] : l;
      st[std::size_t(i) * 2] = std::isfinite(l) ? l : 0.0f;
      st[std::size_t(i) * 2 + 1] = std::isfinite(r) ? r : 0.0f;
    }
    resampler_->push(st.data(), std::size_t(frames));
    resampler_->pull(pending_);
    if (room == 0) return;
  }
}

// ---- WAV writer ----------------------------------------------------------------

bool write_wav(const fs::path& file, const float* x, std::size_t frames, int channels, int rate, int bits,
               std::string& error) {
  if (bits != 16 && bits != 32) {
    error = "bits must be 16 or 32";
    return false;
  }
  const std::size_t bytes = frames * std::size_t(channels) * std::size_t(bits / 8);
  if (bytes > 0xFFFFFFF0ull - 44) {
    error = "too long for a WAV file";
    return false;
  }
  std::vector<std::uint8_t> out(44 + bytes);
  auto put32 = [&](std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + std::size_t(i)] = std::uint8_t(v >> (8 * i));
  };
  auto put16 = [&](std::size_t at, std::uint16_t v) {
    out[at] = std::uint8_t(v);
    out[at + 1] = std::uint8_t(v >> 8);
  };
  std::memcpy(out.data(), "RIFF", 4);
  put32(4, std::uint32_t(36 + bytes));
  std::memcpy(out.data() + 8, "WAVEfmt ", 8);
  put32(16, 16);
  put16(20, bits == 16 ? 1 : 3);
  put16(22, std::uint16_t(channels));
  put32(24, std::uint32_t(rate));
  put32(28, std::uint32_t(rate * channels * (bits / 8)));
  put16(32, std::uint16_t(channels * (bits / 8)));
  put16(34, std::uint16_t(bits));
  std::memcpy(out.data() + 36, "data", 4);
  put32(40, std::uint32_t(bytes));
  for (std::size_t i = 0; i < frames * std::size_t(channels); ++i) {
    const float v = std::isfinite(x[i]) ? x[i] : 0.0f;
    if (bits == 16) {
      const long s = std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
      put16(44 + i * 2, std::uint16_t(std::int16_t(s)));
    } else {
      std::memcpy(out.data() + 44 + i * 4, &v, 4);
    }
  }
  std::ofstream f(file, std::ios::binary | std::ios::trunc);
  if (!f || !f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()))) {
    error = "cannot write file";
    return false;
  }
  return true;
}

}  // namespace d3::audio
