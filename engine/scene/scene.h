// Kinex (D3 Engine) — the scene: a tree of entities with stable ids.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "core/ids.h"
#include "scene/entity.h"

#include "scene/layers.h"

namespace d3 {

// Longest allowed parent chain (a root has depth 0, so depths are 0..max-1).
// Bounds world_transform (O(depth) per entity) for scenes from files and agents.
inline constexpr std::size_t kMaxHierarchyDepth = 256;

class Scene {
 public:
  std::string name = "main";
  // 2D+ layers and the scene's light switch (scene/layers.h); plain data, copied with the scene.
  SceneLayers layers;

  // Creates an entity under `parent` (kNoEntity = root). id == kNoEntity
  // allocates the next id; a given id must be free (used by redo/undo/load).
  // Returns kNoEntity and sets *error on failure.
  EntityId create(std::string name, EntityId parent = kNoEntity, EntityId id = kNoEntity,
                  std::string* error = nullptr);

  // Inserts a full entity (children list is ignored and rebuilt). Parent must exist.
  bool insert(Entity e, std::string* error = nullptr);

  // Replaces name/tags/components/parent of an existing entity, keeping its
  // children. Rejects missing parents and parent cycles.
  bool replace(const Entity& e, std::string* error = nullptr);

  // Removes the entity and its whole subtree; returns removed ids, parents first.
  std::vector<EntityId> destroy(EntityId id);

  // Would set_parent succeed? error codes in *error_code: "NotFound",
  // "ParentNotFound", "ParentCycle", "TooDeep".
  bool check_parent(EntityId id, EntityId parent, std::string* error = nullptr,
                    std::string* error_code = nullptr) const;
  bool set_parent(EntityId id, EntityId parent, std::string* error = nullptr, std::string* error_code = nullptr);

  Entity* find(EntityId id);
  const Entity* find(EntityId id) const;
  const std::map<EntityId, Entity>& entities() const { return entities_; }
  std::vector<EntityId> roots() const;
  // Pre-order (parent before children), children in id order.
  std::vector<EntityId> subtree(EntityId id) const;
  std::size_t size() const { return entities_.size(); }

  EntityId next_id() const { return next_id_; }
  void set_next_id(EntityId id) { next_id_ = id > next_id_ ? id : next_id_; }
  void clear();

  // Transform composed through parents (entities without Transform2D are identity).
  Transform2D world_transform(EntityId id) const;
  // The same for Transform3D (independent of the 2D one). rot is a unit quaternion. Scale is
  // multiplied axis by axis: a turned child of an unevenly scaled parent is not sheared.
  Transform3D world_transform3(EntityId id) const;

 private:
  void link_child(EntityId parent, EntityId child);
  void unlink_child(EntityId parent, EntityId child);
  bool would_cycle(EntityId id, EntityId new_parent) const;
  std::size_t depth_of(EntityId id) const;     // 0 for a root
  std::size_t subtree_height(EntityId id) const;  // 0 for a leaf

  std::map<EntityId, Entity> entities_;
  EntityId next_id_ = 1;
};

}  // namespace d3
