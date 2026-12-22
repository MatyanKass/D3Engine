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
// Shapes that stay put become one mesh; what moves is a separate object, so a rolling crate
// muffles sounds without making the library measure every room again. Shapes without a body
// that a script moves, scales or spawns are objects until they have rested for a while.
#pragma once

#include <cstdint>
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
  // The entity whose collider a sound of `entity` comes from: itself or the nearest parent with one.
  static EntityId owner_of(const Scene& scene, EntityId entity);
  // Where a sound leaves the static shapes of its `owner` and `group`, on the way to the
  // listener. A sound that has sunk a little into a floor or a wall (steps, hits) is lifted out.
  vec2 emission_point(EntityId owner, int group, vec2 pos, vec2 listener) const;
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
  struct Track {  // a shape without a moving body: does it stay where it is?
    EntityId entity = kNoEntity;
    vec2 pos{}, half{};
    float rot = 0;
    bool loose = false;    // an object for now
    double moved = 0;      // when it moved last
    double patience = 1;   // s of rest before it is part of the level again; doubles every time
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
    bool level = false;  // without a body: a piece of the level that a script moves
  };

  void collect(const Input& in);
  void settle_zones();
  void collect_cells(const ICellSim* cells);
  void merge_cells(const ICellSim& cells);
  void join_shapes();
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
  std::vector<Track> tracks_, tracks_before_;  // by entity
  std::vector<Shape> found_;                    // collect(): what has a track
  std::vector<std::size_t> found_track_;
  std::vector<Zone> zones_;                     // as the mesh sees them: a moving one follows in steps
  std::vector<Zone> zones_now_, zones_before_;
  double zone_moved_ = -1e9, zone_followed_ = -1e9;
  struct Built {
    std::vector<Shape> shapes;
    std::vector<Zone> zones;
    float half_depth = 0;
    int room = -1;
    vec2 window{};   // only where the level is cut by it
  } built_;                         // what the mesh was made from
  std::vector<Shape> solids_;       // the same with neighbours joined: the ground as one box, not 1000 tiles
  std::vector<Body> bodies_;
  std::vector<std::uint8_t> cell_blocks_;
  int blocks_w_ = 0, blocks_h_ = 0, block_ = 1;  // block_: cells along the side of one
  vec2 cells_origin_{};
  float cell_size_ = 0;
  struct Scan {  // a look at a big cell world takes several steps
    int row = -1;  // next row of blocks; -1 = not looking
    int w = 0, h = 0, block = 1;
    std::vector<std::uint8_t> kind, blocks, thin;
  } scan_;
  double now_ = 0, last_build_ = -1e9;
  double last_cells_ = -1e9, cells_changed_ = -1e9, cell_wait_ = 1;  // last look, last change, s to wait
  bool beyond_ = false, cells_beyond_ = false;  // the level does not fit the window
  Stats stats_;
};

}  // namespace d3::audio
