// Kinex (D3 Engine) — components (plain data; 2D, and 3D physics at the end). Every field is described
// once in components.cpp (type, range, units, doc); JSON I/O, validation
// schemas, the manifest and (later) the inspector/Luau are generated from that.
// Units: meters, seconds, kilograms, radians. X right, Y up, layer = draw order.
#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/vec.h"

namespace d3 {

struct Entity;

struct Transform2D {
  vec2 pos{};            // m, relative to parent
  float rot = 0.0f;      // rad, counter-clockwise
  vec2 scale{1.0f, 1.0f};
  int layer = 0;         // draw order (Z)
};

struct Sprite {
  std::string image;     // project-relative path
  vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
  vec2 size{1.0f, 1.0f};  // m
};

struct Camera2D {
  float zoom = 1.0f;
  float view_height = 10.0f;  // m visible vertically at zoom 1
};

enum class BodyType { Static, Dynamic, Kinematic };

struct RigidBody2D {
  BodyType type = BodyType::Dynamic;
  float mass = 1.0f;  // kg
  float gravity_scale = 1.0f;
  float linear_damping = 0.0f;
  float angular_damping = 0.0f;
  bool fixed_rotation = false;
  bool bullet = false;
  vec2 velocity{};               // m/s, initial
  float angular_velocity = 0.0f;  // rad/s, initial
};

enum class ColliderShape { Box, Circle };

struct Collider2D {
  ColliderShape shape = ColliderShape::Box;
  vec2 half{0.5f, 0.5f};  // m, box half extents
  float radius = 0.5f;    // m, circle
  float friction = 0.6f;
  float restitution = 0.0f;
  float density = 1.0f;   // kg/m^2
  bool sensor = false;
};

// Mirrors d3g2d::Light2 (D3Graphics 2D light); pos/dir are local to the entity.
struct Light2D {
  enum Kind { Point, Beam, Spot, Sun };  // Sun: directional, 2D+ light only (spec 4.15)
  Kind kind = Point;
  vec2 pos{};
  vec2 dir{1.0f, 0.0f};
  float width = 0.0f;   // m, beam width
  float spread = 0.0f;  // rad, spot cone half-angle
  float power = 1.0f;
  float temperature_k = 6500.0f;
  bool spectral = false;
  // 2D+ light (spec 4.15): the light has a depth of its own.
  float depth = 0.0f;         // m, offset along the depth axis from its layer's z (+ = farther from the camera)
  float dir_depth = 0.0f;     // depth component of `dir` (spot/sun): > 0 shines into the scene
  float radius = 0.05f;       // m, size of the source: bigger = softer shadows (sun: tangent of its angular radius)
  bool casts_shadows = true;
};

// How an entity looks to the 2D+ light along the depth axis (spec 4.15, "light map").
// Without this component a sprite is solid over the whole thickness of its layer.
// With it and no Sprite, the entity's Collider2D shape is an invisible occluder.
struct LightMap2D {
  vec3 transmit{0.0f, 0.0f, 0.0f};  // light let through: 0 = solid, 1 = not there for light, colored = glass
  float depth_near = 0.0f;          // where the thing starts inside the layer's slab, 0 = face toward the camera
  float depth_far = 1.0f;           // where it ends, 1 = far face
};

// Glass for the 2D light (d3g2d Material2 kind Glass). polygon: local, CCW;
// empty = use the entity's Collider2D shape.
struct Glass2D {
  vec3 albedo{1.0f, 1.0f, 1.0f};
  float ior_d = 1.5f;
  float abbe = 50.0f;
  float roughness = 0.0f;
  float bevel = 0.0f;   // m, "3D look" bevel width
  float height = 0.0f;  // m, "3D look" height
  std::vector<vec2> polygon;
};

// Mirror for the 2D light. Segment a-b (local) bent by curvature (1/m,
// 0 = flat, > 0 convex); a non-empty polygon (local, CCW) replaces the segment.
struct Mirror2D {
  vec3 albedo{0.95f, 0.95f, 0.95f};
  float roughness = 0.0f;
  vec2 a{-0.5f, 0.0f};
  vec2 b{0.5f, 0.0f};
  float curvature = 0.0f;
  std::vector<vec2> polygon;
};

// ---- Text and UI (engine/text, engine/ui) ------------------------------------------
enum class TextAlign { Left, Center, Right };
enum class TextVAlign { Top, Middle, Bottom };

// World-space text at the entity (Transform2D: position = anchor point, rotation, scale, layer).
struct Text {
  std::string text;
  std::string font;       // "" = default (Inter), or a project .ttf/.otf
  float size = 0.5f;      // m, em size
  vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
  TextAlign align = TextAlign::Center;    // horizontal, around the entity position
  TextVAlign valign = TextVAlign::Middle;  // vertical, around the entity position
  float wrap_width = 0.0f;  // m; 0 = no wrapping
};

// Screen-space rectangle of a UI element, relative to the parent's UiRect (or the screen).
// Pixels, origin top-left, Y down. Position = parent.pos + anchor * parent.size + offset - pivot * size.
struct UiRect {
  vec2 anchor{0.0f, 0.0f};   // 0..1 of the parent rect (0,0 = top-left, 1,1 = bottom-right)
  vec2 pivot{0.0f, 0.0f};    // 0..1 of this rect placed at the anchor
  vec2 offset{0.0f, 0.0f};   // px
  vec2 size{100.0f, 30.0f};  // px; 0 on an axis = fill the parent on that axis
  bool visible = true;       // hides the element and its children
};

struct UiPanel {
  vec4 color{0.1f, 0.12f, 0.16f, 0.85f};
};

struct UiText {
  std::string text;
  std::string font;
  float size = 18.0f;  // px, em size
  vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
  TextAlign align = TextAlign::Left;
  TextVAlign valign = TextVAlign::Middle;
  bool wrap = false;  // wrap lines at the rect width
};

struct UiButton {
  std::string text;
  std::string font;
  float size = 18.0f;  // px
  vec4 text_color{1.0f, 1.0f, 1.0f, 1.0f};
  vec4 color{0.22f, 0.27f, 0.36f, 1.0f};
  vec4 hover_color{0.3f, 0.37f, 0.5f, 1.0f};
  vec4 pressed_color{0.14f, 0.18f, 0.25f, 1.0f};
  vec4 disabled_color{0.2f, 0.2f, 0.2f, 0.6f};
  bool disabled = false;
  // Runtime state (not saved): set by the UI update every step.
  bool hovered = false;
  bool pressed = false;
};

// Places the UI children one after another: their anchors/offsets are ignored, their
// sizes kept (0 across the stack = fill the inner width/height).
struct UiLayout {
  enum Direction { Vertical, Horizontal };
  Direction direction = Vertical;
  float spacing = 4.0f;                  // px between children
  vec4 padding{4.0f, 4.0f, 4.0f, 4.0f};  // px: left, top, right, bottom
};

struct Script {
  std::string file;  // project-relative .luau
};

// A cell world (D3 Physics, the ReaBox core): a grid of materials (powders, liquids,
// gases, solids) with heat, gas pressure, phase changes, burning and reaction rules.
// The entity's world position is the lower-left corner of cell (0, 0); rotation and
// scale are ignored. Runs inside the fixed physics step; cells.* commands edit it.
struct CellWorld2D {
  enum MaterialSet { Standard };
  int width = 256, height = 144;  // cells
  float cell_size = 0.05f;        // m
  MaterialSet materials = Standard;
  int seed = 1;
  int ticks_per_step = 1;  // cell ticks per physics step; 0 = paused
  bool movement = true, levels = true, pressure = true, heat = true, electricity = true, reactions = true;
  bool humidity = true;  // water soaks into porous cells and dries out
  bool rules = true;     // contact rules (reactions between neighbours), apart from phase changes and burning
  bool machines = true;  // pumps, conveyors, turbines, reactor parts, decay
  float heat_speed = 1.0f;     // multiplies conduction (1 = physical, slow at cm scale)
  float ambient_k = 293.15f;   // K
  bool couple_bodies = true;   // solid/powder cells hold bodies, liquids float them, gas pushes them (D3 Physics)
};

// ---- Audio (engine/audio, D3 Sound core) ----
enum class AudioBus { Music, Sfx, Ui };

// A sound attached to the entity. autoplay: starts when the world runs; impact: plays
// on every physics impact of this entity instead (volume ~ impulse / impact_impulse).
struct AudioSource {
  std::string clip;  // project-relative .wav / .ogg
  float volume = 1.0f;
  float pitch = 1.0f;
  bool loop = false;
  bool spatial = true;
  float min_distance = 1.0f;   // m, full volume inside
  float max_distance = 50.0f;  // m, silent beyond
  AudioBus bus = AudioBus::Sfx;
  int priority = 128;
  bool autoplay = true;
  bool stream = false;  // decode progressively (long Ogg Vorbis music)
  bool impact = false;
  float impact_impulse = 2.0f;  // N*s for full volume
};

// Where the player hears from (one per scene; else the camera). physics_sounds:
// synthesize impact sounds (D3 Physics modal model) for contacts without clips.
struct AudioListener {
  bool propagation_delay = true;  // sound travels at the speed of sound
  bool physics_sounds = false;
  float pan_depth = 2.0f;  // m: listener distance in front of the 2D plane (pan width)
};

enum class ReverbPreset { None, SmallRoom, Hall, Cave, Outdoor };

// Reverb zone: while the listener is inside this box (entity position +- half), the
// room tail uses the preset; the smallest containing zone wins.
struct AudioZone {
  ReverbPreset preset = ReverbPreset::SmallRoom;
  vec2 half{5.0f, 5.0f};  // m
  float wet = 1.0f;       // send scale 0..2
};

// ---- 3D physics (engine/physics3d). Separate from the 2D components: an entity may have
// either, 2D projects never see these. X right, Y up, right-handed. No 3D renderer yet.

struct Transform3D {
  vec3 pos{};                          // m, relative to parent
  vec4 rot{0.0f, 0.0f, 0.0f, 1.0f};    // unit quaternion x, y, z, w (normalized on use)
  vec3 scale{1.0f, 1.0f, 1.0f};        // along the entity's own axes
  bool operator==(const Transform3D&) const = default;
};

struct RigidBody3D {
  BodyType type = BodyType::Dynamic;
  float mass = 0.0f;  // kg; 0 = from the density of the colliders
  float gravity_scale = 1.0f;
  float linear_damping = 0.0f;
  float angular_damping = 0.0f;
  bool fixed_rotation = false;
  bool bullet = false;
  vec3 velocity{};          // m/s, initial, of the center of mass
  vec3 angular_velocity{};  // rad/s, initial, about the world axes
  bool operator==(const RigidBody3D&) const = default;
};

enum class ColliderShape3 { Box, Sphere, Capsule, Cylinder, Hull, Mesh, HeightField };

// Sizes are local; Transform3D.scale applies on top. Mesh and heightfield: static or
// kinematic bodies only.
struct Collider3D {
  ColliderShape3 shape = ColliderShape3::Box;
  vec3 half{0.5f, 0.5f, 0.5f};  // m, box half extents
  float radius = 0.5f;          // m, sphere, capsule, cylinder
  float half_height = 0.5f;     // m, capsule: of the straight part; cylinder: of the whole; along Y
  float friction = 0.6f;
  float restitution = 0.0f;
  float density = 1000.0f;      // kg/m^3 (water: 1000)
  bool sensor = false;
  std::vector<vec3> points;     // m, hull: the cloud; mesh: the vertices
  std::vector<int> indices;     // mesh: 3 per triangle, counter-clockwise from outside
  std::vector<float> heights;   // m, heightfield: columns * rows samples, row (z) by row, centered
  int columns = 0, rows = 0;    // heightfield: samples along x and z
  float cell = 1.0f;            // m, heightfield: between samples
  bool operator==(const Collider3D&) const = default;
};

// Limits that keep an entity file below its 1 MB (scene/serialize_json.cpp).
inline constexpr std::size_t kMaxPoints3D = 4096;
inline constexpr std::size_t kMaxIndices3D = 3 * 8192;
inline constexpr std::size_t kMaxHeights3D = 16384;

// Component names as used in JSON / commands, sorted.
const std::vector<std::string>& component_names();

// JSON schema {"type":"object","properties":{<Component>: object|null}} for
// command params and file validation (with ranges, docs and "x-units").
const nlohmann::json& components_schema();

// {"Transform2D": {...all fields...}, ...} for the components the entity has.
nlohmann::json components_to_json(const Entity& e);

// Applies {"Name": {partial fields} | null, ...}: fields merge into the
// existing (or default) component; null removes it. Validates first; on error
// the entity is unchanged and error names the field.
bool apply_components_json(Entity& e, const nlohmann::json& comps, std::string& error);

bool has_component(const Entity& e, std::string_view name);

// Shortest round-trip JSON number for a float (0.1f -> 0.1).
nlohmann::json float_json(float f);

}  // namespace d3
