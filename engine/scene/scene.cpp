#include "scene/scene.h"

#include <algorithm>
#include <string>

#include "core/detmath.h"
#include "core/quat.h"

namespace d3 {

namespace {
void set_err(std::string* out, std::string text) {
  if (out) *out = std::move(text);
}
}  // namespace

void Scene::link_child(EntityId parent, EntityId child) {
  if (parent == kNoEntity) return;
  auto& ch = entities_.at(parent).children;
  ch.insert(std::lower_bound(ch.begin(), ch.end(), child), child);
}

void Scene::unlink_child(EntityId parent, EntityId child) {
  if (parent == kNoEntity) return;
  auto it = entities_.find(parent);
  if (it == entities_.end()) return;
  auto& ch = it->second.children;
  ch.erase(std::remove(ch.begin(), ch.end(), child), ch.end());
}

bool Scene::would_cycle(EntityId id, EntityId new_parent) const {
  // Walk up from new_parent; reaching id means id would become its own ancestor.
  EntityId cur = new_parent;
  for (std::size_t guard = 0; cur != kNoEntity && guard <= entities_.size(); ++guard) {
    if (cur == id) return true;
    const Entity* e = find(cur);
    if (!e) return false;
    cur = e->parent;
  }
  return cur != kNoEntity;  // pre-existing loop (should not happen)
}

EntityId Scene::create(std::string entity_name, EntityId parent, EntityId id, std::string* error) {
  Entity e;
  e.id = id == kNoEntity ? next_id_ : id;
  e.name = std::move(entity_name);
  e.parent = parent;
  if (!insert(std::move(e), error)) return kNoEntity;
  return id == kNoEntity ? next_id_ - 1 : id;
}

bool Scene::insert(Entity e, std::string* error) {
  if (e.id == kNoEntity) {
    set_err(error, "entity id 0 is reserved");
    return false;
  }
  if (entities_.count(e.id)) {
    set_err(error, "entity id " + std::to_string(e.id) + " already exists");
    return false;
  }
  if (e.parent != kNoEntity && !entities_.count(e.parent)) {
    set_err(error, "parent " + std::to_string(e.parent) + " not found");
    return false;
  }
  if (e.parent == e.id) {
    set_err(error, "entity cannot be its own parent");
    return false;
  }
  if (e.parent != kNoEntity && depth_of(e.parent) + 1 >= kMaxHierarchyDepth) {
    set_err(error, "hierarchy too deep: at most " + std::to_string(kMaxHierarchyDepth) + " levels of parents");
    return false;
  }
  e.children.clear();
  const EntityId id = e.id;
  const EntityId parent = e.parent;
  entities_.emplace(id, std::move(e));
  link_child(parent, id);
  if (id >= next_id_) next_id_ = id + 1;
  return true;
}

bool Scene::replace(const Entity& e, std::string* error) {
  Entity* cur = find(e.id);
  if (!cur) {
    set_err(error, "entity " + std::to_string(e.id) + " not found");
    return false;
  }
  if (e.parent != cur->parent && !set_parent(e.id, e.parent, error)) return false;
  std::vector<EntityId> children = std::move(cur->children);
  *cur = e;
  cur->children = std::move(children);
  return true;
}

std::vector<EntityId> Scene::destroy(EntityId id) {
  std::vector<EntityId> removed = subtree(id);
  if (removed.empty()) return removed;
  unlink_child(entities_.at(id).parent, id);
  for (EntityId r : removed) entities_.erase(r);
  return removed;
}

bool Scene::check_parent(EntityId id, EntityId parent, std::string* error, std::string* error_code) const {
  if (!find(id)) {
    set_err(error, "entity " + std::to_string(id) + " not found");
    set_err(error_code, "NotFound");
    return false;
  }
  if (parent != kNoEntity && !find(parent)) {
    set_err(error, "parent " + std::to_string(parent) + " not found");
    set_err(error_code, "ParentNotFound");
    return false;
  }
  if (parent != kNoEntity && would_cycle(id, parent)) {
    set_err(error, "making " + std::to_string(parent) + " the parent of " + std::to_string(id) +
                       " would create a parent cycle");
    set_err(error_code, "ParentCycle");
    return false;
  }
  if (parent != kNoEntity && depth_of(parent) + 1 + subtree_height(id) >= kMaxHierarchyDepth) {
    set_err(error, "hierarchy too deep: at most " + std::to_string(kMaxHierarchyDepth) + " levels of parents");
    set_err(error_code, "TooDeep");
    return false;
  }
  return true;
}

std::size_t Scene::depth_of(EntityId id) const {
  std::size_t d = 0;
  for (const Entity* e = find(id); e && e->parent != kNoEntity && d <= entities_.size(); e = find(e->parent)) ++d;
  return d;
}

std::size_t Scene::subtree_height(EntityId id) const {
  std::size_t best = 0;
  std::vector<std::pair<EntityId, std::size_t>> stack{{id, 0}};
  std::size_t visited = 0;
  while (!stack.empty() && visited++ <= entities_.size()) {
    const auto [cur, h] = stack.back();
    stack.pop_back();
    best = h > best ? h : best;
    if (const Entity* e = find(cur))
      for (EntityId c : e->children) stack.push_back({c, h + 1});
  }
  return best;
}

bool Scene::set_parent(EntityId id, EntityId parent, std::string* error, std::string* error_code) {
  if (!check_parent(id, parent, error, error_code)) return false;
  Entity* e = find(id);
  if (e->parent == parent) return true;
  unlink_child(e->parent, id);
  e->parent = parent;
  link_child(parent, id);
  return true;
}

Entity* Scene::find(EntityId id) {
  auto it = entities_.find(id);
  return it == entities_.end() ? nullptr : &it->second;
}

const Entity* Scene::find(EntityId id) const {
  auto it = entities_.find(id);
  return it == entities_.end() ? nullptr : &it->second;
}

std::vector<EntityId> Scene::roots() const {
  std::vector<EntityId> out;
  for (const auto& [id, e] : entities_)
    if (e.parent == kNoEntity) out.push_back(id);
  return out;
}

std::vector<EntityId> Scene::subtree(EntityId id) const {
  std::vector<EntityId> out;
  if (!find(id)) return out;
  std::vector<EntityId> stack{id};
  while (!stack.empty() && out.size() <= entities_.size()) {
    const EntityId cur = stack.back();
    stack.pop_back();
    out.push_back(cur);
    const Entity* e = find(cur);
    for (auto it = e->children.rbegin(); it != e->children.rend(); ++it) stack.push_back(*it);
  }
  return out;
}

void Scene::clear() {
  entities_.clear();
  next_id_ = 1;
  layers = SceneLayers{};
}

Transform2D Scene::world_transform(EntityId id) const {
  // Collect the chain root..id (bounded, in case of a corrupt tree).
  std::vector<const Entity*> chain;
  for (const Entity* e = find(id); e && chain.size() <= entities_.size(); e = find(e->parent)) chain.push_back(e);
  Transform2D w;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (!(*it)->transform) continue;
    const Transform2D& l = *(*it)->transform;
    const double c = detmath::cos(w.rot), s = detmath::sin(w.rot);
    const double lx = static_cast<double>(w.scale.x) * l.pos.x;
    const double ly = static_cast<double>(w.scale.y) * l.pos.y;
    w.pos.x = static_cast<float>(w.pos.x + (c * lx - s * ly));
    w.pos.y = static_cast<float>(w.pos.y + (s * lx + c * ly));
    w.rot += l.rot;
    w.scale = {w.scale.x * l.scale.x, w.scale.y * l.scale.y};
    w.layer = l.layer;
  }
  return w;
}

Transform3D Scene::world_transform3(EntityId id) const {
  std::vector<const Entity*> chain;
  for (const Entity* e = find(id); e && chain.size() <= entities_.size(); e = find(e->parent)) chain.push_back(e);
  Transform3D w;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (!(*it)->transform3) continue;
    const Transform3D& l = *(*it)->transform3;
    const vec3 d = quat_rotate(w.rot, {w.scale.x * l.pos.x, w.scale.y * l.pos.y, w.scale.z * l.pos.z});
    w.pos = {w.pos.x + d.x, w.pos.y + d.y, w.pos.z + d.z};
    w.rot = quat_normalize(quat_mul(w.rot, l.rot));
    w.scale = {w.scale.x * l.scale.x, w.scale.y * l.scale.y, w.scale.z * l.scale.z};
  }
  return w;
}

}  // namespace d3
