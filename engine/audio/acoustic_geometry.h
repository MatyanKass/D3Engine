// Kinex audio — what the D3 Sound library hears of a scene: colliders (and the cell world)
// turned into 3D acoustic geometry. Used by D3SoundAudio only.
//
// A 2D level is a slice of a 3D one. Every solid shape is pulled along the depth axis and
// the slice is closed by a front and a back plane, else sound would walk around each wall
// in the third dimension. The planes decide how the place echoes, so they follow the
// level: where walls surround a point on most sides the planes are hard (a cave, a room),
// in the open they absorb almost everything. An AudioZone overrides that inside its box.
//
// Depth 0 is the plane the game is played in; the listener hears it from +pan_depth.
// Shapes that stay put become one mesh; bodies that move are separate objects, so a rolling
// crate muffles sounds without making the library measure every room again.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "core/ids.h"
#include "core/vec.h"
#include "scene/components.h"

struct d3s_scene;

namespace d3 {
class Scene;
class ICellSim;
}  // namespace d3

namespace d3::audio {

class AcousticGeometry {
 public:
  struct Input {
    const Scene& scene;
    const ICellSim* cells = nullptr;
    vec2 listener{};
    EntityId listener_entity = kNoEntity;
    float pan_depth = 2.0f;
    std::string room = "none";  // audio.set_reverb outside every AudioZone; "none" = by the level's shape
    double dt = 0;
  };

  AcousticGeometry();
  ~AcousticGeometry();
  AcousticGeometry(const AcousticGeometry&) = delete;
  AcousticGeometry& operator=(const AcousticGeometry&) = delete;

  // Once per step. True: scene() changed, hand it to the library again.
  bool update(const Input& in);
  d3s_scene* scene() const { return scene_; }

  // The body an entity belongs to, as a D3 Sound group: it does not muffle its own sounds.
  static int group_of(const Scene& scene, EntityId entity);
  // Where the sound of `entity` leaves its own static shape, on the way to the listener.
  vec2 emission_point(EntityId entity, vec2 pos, vec2 listener) const;
  // The nearest point outside static shapes (a camera may look into the ground).
  vec2 free_point(vec2 p) const;

  struct Stats {
    int still = 0, moving = 0;  // shapes
    int triangles = 0;
    int rebuilds = 0;           // of the mesh
  };
  const Stats& stats() const { return stats_; }

 private:
  struct Shape {
    EntityId entity = kNoEntity;
    bool circle = false;
    vec2 pos{}, half{};  // circle: half.x = radius
    float rot = 0;
    int material = 0;
    int group = 0;
    bool operator==(const Shape&) const = default;
    bool contains(vec2 p, float margin = 0) const;
  };
  struct Zone {
    vec2 pos{}, half{};
    int surface = 0;
    bool operator==(const Zone&) const = default;
  };
  struct Body {
    Shape shape;
    int object = -1;
    bool seen = false;
  };

  void collect(const Input& in);
  void collect_cells(const ICellSim* cells);
  void build();
  bool sync_bodies();
  bool in_window(vec2 p, float reach) const;

  d3s_scene* scene_ = nullptr;
  std::vector<int> surfaces_;       // material ids of the closing planes, by Surface
  int soft_ = 0;                    // sand, earth, snow
  int material_of(SoundSurface s) const;
  int material_of_cell(const std::string& name, bool powder) const;
  float half_depth_ = 3.0f;
  vec2 window_{};                   // centre of the part of the level that is heard
  bool have_window_ = false;
  int room_ = -1;                   // surface of audio.set_reverb, -1 = by the level's shape

  std::vector<Shape> still_, moving_, cells_;  // now
  std::vector<Zone> zones_;
  struct Built {
    std::vector<Shape> shapes;
    std::vector<Zone> zones;
    float half_depth = 0;
    int room = -1;
    vec2 window{};   // only where the level is cut by it
    bool operator==(const Built&) const = default;
  } built_;                         // what the mesh was made from
  std::set<EntityId> restless_;     // static shapes that something moves
  std::vector<Body> bodies_;
  std::vector<std::uint8_t> cell_blocks_;
  int blocks_w_ = 0, blocks_h_ = 0;
  double now_ = 0, last_build_ = -1e9;
  double last_cells_ = -1e9, cells_changed_ = -1e9, cell_wait_ = 1;  // last look, last change, s to wait
  bool beyond_ = false, cells_beyond_ = false;  // the level does not fit the window
  Stats stats_;
};

}  // namespace d3::audio
