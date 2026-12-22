// The 3D world in the replies of playtest.step and playtest.predict: which bodies and
// characters move, and where a copy of the world goes. No renderer needed.
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "physics3d/physics3d.h"

namespace d3 {

class Scene;

struct Report3 {
  nlohmann::json bodies = nlohmann::json::array();  // [{id, name, pos, vel, resting}], id order
  std::string text;                                 // the same in words; empty without any
};
// Bodies and characters that can move, at most `limit` of them.
Report3 report_moving3(const IPhysics3D& world, const Scene& scene, std::size_t limit);

// A copy of a running 3D world that is stepped ahead. Never touches the original or the scene.
class Prediction3 {
 public:
  // `running`: null = the scene at rest on the backend `name`. Without 3D bodies, or in a build
  // without 3D physics, active() is false and nothing costs anything.
  Prediction3(const IPhysics3D* running, const Scene& scene, const std::string& name);
  bool active() const { return world_ != nullptr; }
  std::vector<Contact3> step(double dt);
  void mark();  // remember where everything is
  Report3 result(const Scene& scene, std::size_t limit) const;  // bodies: {id, name, start, end, moved_m, end_velocity, at_rest, path}

 private:
  std::unique_ptr<IPhysics3D> world_;
  std::map<EntityId, std::vector<vec3>> path_;
};

}  // namespace d3
