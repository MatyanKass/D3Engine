#include "physics3d/backends.h"

#include <algorithm>
#include <map>
#include <mutex>

#include "core/log.h"

namespace d3 {

namespace {

bool valid_name(const std::string& n) {
  return !n.empty() && n.size() <= 64 && std::all_of(n.begin(), n.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

struct List {
  std::mutex mu;
  std::map<std::string, Physics3DBackendInfo> by_name;  // sorted: deterministic listings
};

List& list() {
  static List l;
  return l;
}

}  // namespace

bool register_physics3d_backend(Physics3DBackendInfo info) {
  if (!valid_name(info.name) || !info.create) {
    Log::error("physics3d: backend '{}' rejected (name must be [a-z0-9_-]{{1,64}} and have a factory)", info.name);
    return false;
  }
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  const std::string name = info.name;
  if (l.by_name.emplace(name, std::move(info)).second) return true;
  Log::error("physics3d: backend '{}' is already registered", name);
  return false;
}

std::vector<Physics3DBackendInfo> physics3d_backends() {
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  std::vector<Physics3DBackendInfo> out;
  for (const auto& [name, info] : l.by_name) out.push_back(info);
  return out;
}

std::unique_ptr<IPhysics3D> make_physics3d(const std::string& name, std::string& error) {
  const std::string want = name.empty() ? kDefaultPhysics3DBackend : name;
  std::string known;
  for (const Physics3DBackendInfo& b : physics3d_backends()) {
    if (b.name == want) {
      auto world = b.create();
      if (!world) error = "3D physics backend '" + want + "' failed to create a world";
      return world;
    }
    known += (known.empty() ? "" : ", ") + b.name;
  }
  error = "unknown 3D physics backend '" + want + "' (available: " + (known.empty() ? "none in this build" : known) + ")";
  return nullptr;
}

}  // namespace d3
