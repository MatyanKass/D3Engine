#include "physics2d/backends.h"

#include <algorithm>
#include <map>
#include <mutex>

#include "core/log.h"

namespace d3 {

namespace {

bool valid_name(const std::string& n) {
  if (n.empty() || n.size() > 64) return false;
  return std::all_of(n.begin(), n.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

struct List {
  std::mutex mu;
  std::map<std::string, PhysicsBackendInfo> by_name;  // sorted: deterministic listings
};

List& list() {
  static List l;
  return l;
}

void add_locked(List& l, PhysicsBackendInfo info) {
  if (!valid_name(info.name) || !info.create) {
    Log::error("physics: backend '{}' rejected (name must be [a-z0-9_-]{{1,64}} and have a factory)", info.name);
    return;
  }
  if (l.by_name.count(info.name)) {
    Log::error("physics: backend '{}' is already registered", info.name);
    return;
  }
  const std::string name = info.name;
  l.by_name.emplace(name, std::move(info));
}

}  // namespace

bool register_physics_backend(PhysicsBackendInfo info) {
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  const std::size_t before = l.by_name.size();
  add_locked(l, std::move(info));
  return l.by_name.size() > before;
}

std::vector<PhysicsBackendInfo> physics_backends() {
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  std::vector<PhysicsBackendInfo> out;
  out.reserve(l.by_name.size());
  for (const auto& [name, info] : l.by_name) out.push_back(info);
  return out;
}

std::string default_physics_backend() {
  List& l = list();
  std::lock_guard<std::mutex> lock(l.mu);
  return l.by_name.count(kPreferredPhysicsBackend) ? kPreferredPhysicsBackend : kFallbackPhysicsBackend;
}

std::unique_ptr<IPhysics2D> make_physics(const std::string& name, std::string& error) {
  const std::string want = name.empty() ? default_physics_backend() : name;
  std::function<std::unique_ptr<IPhysics2D>()> create;
  std::string known;
  {
    List& l = list();
    std::lock_guard<std::mutex> lock(l.mu);
    if (auto it = l.by_name.find(want); it != l.by_name.end()) create = it->second.create;
    for (const auto& [n, info] : l.by_name) known += (known.empty() ? "" : ", ") + n;
  }
  if (!create) {
    error = "unknown physics backend '" + want + "' (available: " + (known.empty() ? "none in this build" : known) +
            ")";
    return nullptr;
  }
  auto world = create();
  if (!world) error = "physics backend '" + want + "' failed to create a world";
  return world;
}

}  // namespace d3
