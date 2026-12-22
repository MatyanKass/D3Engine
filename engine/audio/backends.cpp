#include "audio/backends.h"

#include <algorithm>
#include <map>
#include <mutex>

#include "core/log.h"

namespace d3 {

namespace {

struct List {
  std::mutex mu;
  std::map<std::string, AudioBackendInfo> by_name;  // sorted: deterministic listings
};

List& list() {
  static List l;
  return l;
}

bool valid_name(const std::string& n) {
  return !n.empty() && n.size() <= 64 && std::all_of(n.begin(), n.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

}  // namespace

bool register_audio_backend(AudioBackendInfo info) {
  if (!valid_name(info.name) || !info.create) {
    Log::error("audio: backend '{}' rejected (name must be [a-z0-9_-]{{1,64}} and have a factory)", info.name);
    return false;
  }
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  const std::string name = info.name;
  const bool added = l.by_name.emplace(name, std::move(info)).second;
  if (!added) Log::error("audio: backend '{}' is already registered", name);
  return added;
}

std::vector<AudioBackendInfo> audio_backends() {
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  std::vector<AudioBackendInfo> out;
  for (const auto& [name, info] : l.by_name) out.push_back(info);
  return out;
}

std::unique_ptr<audio::IAudioRuntime> make_audio(const std::string& name, int max_voices, std::string& error) {
  const std::string want = name.empty() ? kDefaultAudioBackend : name;
  std::string known;
  for (const AudioBackendInfo& b : audio_backends()) {
    if (b.name == want) return b.create(max_voices, error);
    known += (known.empty() ? "" : ", ") + b.name;
  }
  error = "no audio backend '" + want + "' in this build (available: " + (known.empty() ? "none" : known) + ")";
  return nullptr;
}

}  // namespace d3
