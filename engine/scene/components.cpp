#include "scene/components.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "commands/schema.h"
#include "core/log.h"
#include "scene/entity.h"

namespace d3 {

using nlohmann::json;

json float_json(float f) {
  if (!std::isfinite(f)) {
    // JSON has no NaN/Inf. Commands reject them on input, so this is a value that went bad
    // inside the engine (e.g. a simulation blew up): say so instead of quietly saving 0.
    static int warned = 0;
    if (warned < 5 && ++warned)
      Log::warn("a non-finite number was written as 0 (a component value became NaN or infinite)");
    return 0.0;
  }
  char buf[64];
  const auto res = std::to_chars(buf, buf + sizeof(buf), f);  // shortest round-trip for float
  *res.ptr = '\0';
  return std::strtod(buf, nullptr);
}

namespace {

constexpr std::size_t kMaxPolygonPoints = 256;
constexpr std::size_t kMaxString = 1024;

struct Field {
  std::string name;
  json schema;
  std::function<json(const void*)> get;
  std::function<bool(void*, const json&, std::string&)> set;  // input already schema-validated
};

struct ComponentType {
  std::string name;
  json schema;
  std::vector<Field> fields;
  std::function<const void*(const Entity&)> get;  // nullptr if absent
  std::function<void*(Entity&)> ensure;
  std::function<void(Entity&)> remove;
};

json number_schema(const char* doc, const char* units, std::optional<double> mn, std::optional<double> mx) {
  json s{{"type", "number"}, {"description", doc}};
  if (units) s["x-units"] = units;
  if (mn) s["minimum"] = *mn;
  if (mx) s["maximum"] = *mx;
  return s;
}

json vec_schema(std::size_t n, const char* doc, const char* units, std::optional<double> mn,
                std::optional<double> mx) {
  json item{{"type", "number"}};
  if (mn) item["minimum"] = *mn;
  if (mx) item["maximum"] = *mx;
  json s{{"type", "array"}, {"items", item}, {"minItems", n}, {"maxItems", n}, {"description", doc}};
  if (units) s["x-units"] = units;
  return s;
}

bool to_float(const json& j, float& out, std::string& err) {
  const double d = j.get<double>();
  const auto f = static_cast<float>(d);
  if (!std::isfinite(f)) {
    err = "number out of range: " + j.dump();
    return false;
  }
  out = f;
  return true;
}

template <class C>
class Builder {
 public:
  Builder(std::string name, const char* doc, std::optional<C> Entity::*slot) {
    t_.name = std::move(name);
    t_.schema = json{{"type", json::array({"object", "null"})},
                     {"description", doc},
                     {"properties", json::object()},
                     {"additionalProperties", false}};
    t_.get = [slot](const Entity& e) -> const void* { return (e.*slot) ? &*(e.*slot) : nullptr; };
    t_.ensure = [slot](Entity& e) -> void* {
      if (!(e.*slot)) (e.*slot).emplace();
      return &*(e.*slot);
    };
    t_.remove = [slot](Entity& e) { (e.*slot).reset(); };
  }

  template <class T>
  Builder& f(T C::*m, const char* name, const char* doc, const char* units = nullptr,
             std::optional<double> mn = std::nullopt, std::optional<double> mx = std::nullopt) {
    Field fd;
    fd.name = name;
    if constexpr (std::is_same_v<T, float>) {
      fd.schema = number_schema(doc, units, mn, mx);
      fd.get = [m](const void* p) { return float_json(static_cast<const C*>(p)->*m); };
      fd.set = [m](void* p, const json& j, std::string& err) { return to_float(j, static_cast<C*>(p)->*m, err); };
    } else if constexpr (std::is_same_v<T, int>) {
      fd.schema = number_schema(doc, units, mn ? mn : -2147483648.0, mx ? mx : 2147483647.0);
      fd.schema["type"] = "integer";
      fd.get = [m](const void* p) { return json(static_cast<const C*>(p)->*m); };
      fd.set = [m](void* p, const json& j, std::string&) {
        static_cast<C*>(p)->*m = static_cast<int>(j.get<double>());
        return true;
      };
    } else if constexpr (std::is_same_v<T, bool>) {
      fd.schema = json{{"type", "boolean"}, {"description", doc}};
      fd.get = [m](const void* p) { return json(static_cast<const C*>(p)->*m); };
      fd.set = [m](void* p, const json& j, std::string&) {
        static_cast<C*>(p)->*m = j.get<bool>();
        return true;
      };
    } else if constexpr (std::is_same_v<T, std::string>) {
      fd.schema = json{{"type", "string"}, {"maxLength", kMaxString}, {"description", doc}};
      fd.get = [m](const void* p) { return json(static_cast<const C*>(p)->*m); };
      fd.set = [m](void* p, const json& j, std::string&) {
        static_cast<C*>(p)->*m = j.get<std::string>();
        return true;
      };
    } else if constexpr (std::is_same_v<T, vec2>) {
      fd.schema = vec_schema(2, doc, units, mn, mx);
      fd.get = [m](const void* p) {
        const vec2& v = static_cast<const C*>(p)->*m;
        return json::array({float_json(v.x), float_json(v.y)});
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        vec2 v;
        if (!to_float(j[0], v.x, err) || !to_float(j[1], v.y, err)) return false;
        static_cast<C*>(p)->*m = v;
        return true;
      };
    } else if constexpr (std::is_same_v<T, vec3>) {
      fd.schema = vec_schema(3, doc, units, mn, mx);
      fd.get = [m](const void* p) {
        const vec3& v = static_cast<const C*>(p)->*m;
        return json::array({float_json(v.x), float_json(v.y), float_json(v.z)});
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        vec3 v;
        if (!to_float(j[0], v.x, err) || !to_float(j[1], v.y, err) || !to_float(j[2], v.z, err)) return false;
        static_cast<C*>(p)->*m = v;
        return true;
      };
    } else if constexpr (std::is_same_v<T, vec4>) {
      fd.schema = vec_schema(4, doc, units, mn, mx);
      fd.get = [m](const void* p) {
        const vec4& v = static_cast<const C*>(p)->*m;
        return json::array({float_json(v.x), float_json(v.y), float_json(v.z), float_json(v.w)});
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        vec4 v;
        if (!to_float(j[0], v.x, err) || !to_float(j[1], v.y, err) || !to_float(j[2], v.z, err) ||
            !to_float(j[3], v.w, err))
          return false;
        static_cast<C*>(p)->*m = v;
        return true;
      };
    } else if constexpr (std::is_same_v<T, std::vector<vec2>>) {
      fd.schema = json{{"type", "array"},
                       {"items", vec_schema(2, "point", units, mn, mx)},
                       {"maxItems", kMaxPolygonPoints},
                       {"description", doc}};
      if (units) fd.schema["x-units"] = units;
      fd.get = [m](const void* p) {
        json arr = json::array();
        for (const vec2& v : static_cast<const C*>(p)->*m) arr.push_back(json::array({float_json(v.x), float_json(v.y)}));
        return arr;
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        std::vector<vec2> pts;
        pts.reserve(j.size());
        for (const auto& item : j) {
          vec2 v;
          if (!to_float(item[0], v.x, err) || !to_float(item[1], v.y, err)) return false;
          pts.push_back(v);
        }
        static_cast<C*>(p)->*m = std::move(pts);
        return true;
      };
    } else if constexpr (std::is_same_v<T, std::vector<vec3>>) {
      fd.schema = json{{"type", "array"},
                       {"items", vec_schema(3, "point", units, mn, mx)},
                       {"maxItems", kMaxPoints3D},
                       {"description", doc}};
      if (units) fd.schema["x-units"] = units;
      fd.get = [m](const void* p) {
        json arr = json::array();
        for (const vec3& v : static_cast<const C*>(p)->*m)
          arr.push_back(json::array({float_json(v.x), float_json(v.y), float_json(v.z)}));
        return arr;
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        std::vector<vec3> pts;
        pts.reserve(j.size());
        for (const auto& item : j) {
          vec3 v;
          if (!to_float(item[0], v.x, err) || !to_float(item[1], v.y, err) || !to_float(item[2], v.z, err)) return false;
          pts.push_back(v);
        }
        static_cast<C*>(p)->*m = std::move(pts);
        return true;
      };
    } else if constexpr (std::is_same_v<T, std::vector<float>>) {
      fd.schema = json{{"type", "array"},
                       {"items", number_schema("value", units, mn, mx)},
                       {"maxItems", kMaxHeights3D},
                       {"description", doc}};
      if (units) fd.schema["x-units"] = units;
      fd.get = [m](const void* p) {
        json arr = json::array();
        for (float v : static_cast<const C*>(p)->*m) arr.push_back(float_json(v));
        return arr;
      };
      fd.set = [m](void* p, const json& j, std::string& err) {
        std::vector<float> vals(j.size());
        for (std::size_t i = 0; i < vals.size(); ++i)
          if (!to_float(j[i], vals[i], err)) return false;
        static_cast<C*>(p)->*m = std::move(vals);
        return true;
      };
    } else if constexpr (std::is_same_v<T, std::vector<int>>) {
      json item = number_schema("index", nullptr, mn ? mn : 0.0, mx ? mx : 2147483647.0);
      item["type"] = "integer";
      fd.schema = json{{"type", "array"}, {"items", item}, {"maxItems", kMaxIndices3D}, {"description", doc}};
      fd.get = [m](const void* p) { return json(static_cast<const C*>(p)->*m); };
      fd.set = [m](void* p, const json& j, std::string&) {
        std::vector<int> vals;
        vals.reserve(j.size());
        for (const auto& v : j) vals.push_back(static_cast<int>(v.get<double>()));
        static_cast<C*>(p)->*m = std::move(vals);
        return true;
      };
    } else {
      static_assert(sizeof(T) == 0, "unsupported component field type");
    }
    add(std::move(fd));
    return *this;
  }

  template <class E>
  Builder& e(E C::*m, const char* name, const char* doc, std::vector<std::pair<const char*, E>> values) {
    Field fd;
    fd.name = name;
    json names = json::array();
    for (const auto& [n, v] : values) names.push_back(n);
    fd.schema = json{{"type", "string"}, {"enum", names}, {"description", doc}};
    fd.get = [m, values](const void* p) {
      const E v = static_cast<const C*>(p)->*m;
      for (const auto& [n, val] : values)
        if (val == v) return json(n);
      return json(values.front().first);
    };
    fd.set = [m, values](void* p, const json& j, std::string& err) {
      const std::string s = j.get<std::string>();
      for (const auto& [n, val] : values)
        if (s == n) {
          static_cast<C*>(p)->*m = val;
          return true;
        }
      err = "unknown value '" + s + "'";
      return false;
    };
    add(std::move(fd));
    return *this;
  }

  ComponentType done() { return std::move(t_); }

 private:
  void add(Field fd) {
    t_.schema["properties"][fd.name] = fd.schema;
    t_.fields.push_back(std::move(fd));
  }
  ComponentType t_;
};

std::vector<ComponentType> build_types() {
  std::vector<ComponentType> v;
  v.push_back(Builder<AudioListener>("AudioListener", "Where sound is heard from (else the camera).",
                                     &Entity::audio_listener)
                  .f(&AudioListener::propagation_delay, "propagation_delay", "sound arrives at the speed of sound")
                  .f(&AudioListener::physics_sounds, "physics_sounds",
                     "synthesize impact sounds for physics contacts without an impact clip")
                  .f(&AudioListener::pan_depth, "pan_depth", "listener distance in front of the plane (pan width)",
                     "m", 0.01, 1e4)
                  .done());
  v.push_back(Builder<AudioSource>("AudioSource", "A sound on this entity (D3 Sound: pan, distance, air, reverb).",
                                   &Entity::audio_source)
                  .f(&AudioSource::clip, "clip", "project-relative .wav or .ogg")
                  .f(&AudioSource::volume, "volume", "amplitude", nullptr, 0.0, 4.0)
                  .f(&AudioSource::pitch, "pitch", "playback rate", nullptr, 0.05, 8.0)
                  .f(&AudioSource::loop, "loop", "repeat")
                  .f(&AudioSource::spatial, "spatial", "positioned at the entity (pan, distance, air, delay)")
                  .f(&AudioSource::min_distance, "min_distance", "full volume inside", "m", 0.0, 1e5)
                  .f(&AudioSource::max_distance, "max_distance", "silent beyond", "m", 0.0, 1e5)
                  .e(&AudioSource::bus, "bus", "mixer bus",
                     {{"sfx", AudioBus::Sfx}, {"music", AudioBus::Music}, {"ui", AudioBus::Ui}})
                  .f(&AudioSource::priority, "priority", "higher wins when voices run out", nullptr, 0.0, 255.0)
                  .f(&AudioSource::autoplay, "autoplay", "start when the world runs")
                  .f(&AudioSource::stream, "stream", "decode progressively (long Ogg Vorbis music)")
                  .f(&AudioSource::impact, "impact", "play on physics impacts of this entity instead of autoplay")
                  .f(&AudioSource::impact_impulse, "impact_impulse", "impulse for full volume", "N*s", 0.001, 1e6)
                  .done());
  v.push_back(Builder<AudioZone>("AudioZone", "Reverb zone: the room the listener hears while inside the box.",
                                 &Entity::audio_zone)
                  .e(&AudioZone::preset, "preset", "room preset",
                     {{"small_room", ReverbPreset::SmallRoom}, {"none", ReverbPreset::None},
                      {"hall", ReverbPreset::Hall}, {"cave", ReverbPreset::Cave}, {"outdoor", ReverbPreset::Outdoor}})
                  .f(&AudioZone::half, "half", "box half extents around the entity", "m", 0.0, 1e6)
                  .f(&AudioZone::wet, "wet", "reverb send scale", nullptr, 0.0, 2.0)
                  .done());
  v.push_back(Builder<Camera2D>("Camera2D", "2D orthographic camera.", &Entity::camera)
                  .f(&Camera2D::zoom, "zoom", "zoom factor (2 = things look twice as big)", nullptr, 0.001, 1000.0)
                  .f(&Camera2D::view_height, "view_height", "world height visible at zoom 1", "m", 0.001, 1e6)
                  .done());
  v.push_back(Builder<CellWorld2D>("CellWorld2D",
                                   "Cell world (D3 Physics, ReaBox core): powders, liquids, gases, heat, pressure, fire. "
                                   "Lower-left corner at the entity position; edit cells with cells.*.",
                                   &Entity::cells)
                  .f(&CellWorld2D::width, "width", "cells across", nullptr, 8.0, 2048.0)
                  .f(&CellWorld2D::height, "height", "cells up", nullptr, 8.0, 2048.0)
                  .f(&CellWorld2D::cell_size, "cell_size", "side of one cell", "m", 0.001, 10.0)
                  .e(&CellWorld2D::materials, "materials", "material set", {{"standard", CellWorld2D::Standard}})
                  .f(&CellWorld2D::seed, "seed", "seed of the random choices (same seed, same world)", nullptr, 0.0,
                     2147483647.0)
                  .f(&CellWorld2D::ticks_per_step, "ticks_per_step", "cell ticks per physics step; 0 = paused", nullptr,
                     0.0, 8.0)
                  .f(&CellWorld2D::movement, "movement", "powders fall, liquids spread, gases rise")
                  .f(&CellWorld2D::levels, "levels", "connected liquids even out their levels")
                  .f(&CellWorld2D::pressure, "pressure", "gas flows from high to low pressure")
                  .f(&CellWorld2D::heat, "heat", "heat conduction")
                  .f(&CellWorld2D::electricity, "electricity", "currents in conducting cells")
                  .f(&CellWorld2D::reactions, "reactions", "phase changes and burning")
                  .f(&CellWorld2D::rules, "rules", "contact rules: reactions between neighbouring materials")
                  .f(&CellWorld2D::humidity, "humidity", "water soaks into porous cells and dries out")
                  .f(&CellWorld2D::machines, "machines", "pumps, conveyors, turbines, reactor parts, decay")
                  .f(&CellWorld2D::heat_speed, "heat_speed", "conduction multiplier (1 = physical)", nullptr, 0.0, 1e6)
                  .f(&CellWorld2D::ambient_k, "ambient_k", "ambient temperature", "K", 1.0, 10000.0)
                  .f(&CellWorld2D::couple_bodies, "couple_bodies",
                     "solid/powder cells hold bodies, liquids float them, gas pressure pushes them (D3 Physics)")
                  .done());
  v.push_back(Builder<Collider2D>("Collider2D", "Collision shape for 2D physics.", &Entity::collider)
                  .e(&Collider2D::shape, "shape", "shape kind",
                     {{"box", ColliderShape::Box}, {"circle", ColliderShape::Circle}})
                  .f(&Collider2D::half, "half", "box half extents", "m", 0.0, 1e6)
                  .f(&Collider2D::radius, "radius", "circle radius", "m", 0.0, 1e6)
                  .f(&Collider2D::friction, "friction", "Coulomb friction", nullptr, 0.0, 100.0)
                  .f(&Collider2D::restitution, "restitution", "bounciness (0 = none, 1 = perfect)", nullptr, 0.0, 10.0)
                  .f(&Collider2D::density, "density", "mass per area", "kg/m^2", 0.0, 1e9)
                  .f(&Collider2D::sensor, "sensor", "trigger only: reports touches, no collision response")
                  .done());
  v.push_back(Builder<Glass2D>("Glass2D", "Glass for 2D light: refracts and disperses light.", &Entity::glass)
                  .f(&Glass2D::albedo, "albedo", "transmission tint (linear RGB)", nullptr, 0.0, 1.0)
                  .f(&Glass2D::ior_d, "ior_d", "index of refraction at 587.6 nm", nullptr, 1.0, 4.0)
                  .f(&Glass2D::abbe, "abbe", "Abbe number (lower = stronger dispersion)", nullptr, 1.0, 200.0)
                  .f(&Glass2D::roughness, "roughness", "surface roughness", nullptr, 0.0, 1.0)
                  .f(&Glass2D::bevel, "bevel", "bevel width for the 3D look", "m", 0.0, 1e3)
                  .f(&Glass2D::height, "height", "height for the 3D look", "m", 0.0, 1e3)
                  .f(&Glass2D::polygon, "polygon", "local outline, CCW; empty = use Collider2D", "m", -1e6, 1e6)
                  .done());
  v.push_back(Builder<Light2D>("Light2D", "2D light source (D3 Graphics 2D light).", &Entity::light)
                  .e(&Light2D::kind, "kind", "light kind",
                     {{"point", Light2D::Point}, {"beam", Light2D::Beam}, {"spot", Light2D::Spot},
                      {"sun", Light2D::Sun}})
                  .f(&Light2D::pos, "pos", "offset from the entity", "m", -1e6, 1e6)
                  .f(&Light2D::dir, "dir", "direction (beam/spot), local", nullptr, -1e6, 1e6)
                  .f(&Light2D::width, "width", "beam width", "m", 0.0, 1e6)
                  .f(&Light2D::spread, "spread", "spot cone half-angle", "rad", 0.0, 3.1416)
                  .f(&Light2D::power, "power", "emitted power (relative)", nullptr, 0.0, 1e9)
                  .f(&Light2D::temperature_k, "temperature_k", "color temperature", "K", 500.0, 40000.0)
                  .f(&Light2D::spectral, "spectral", "trace per wavelength (dispersion in glass)")
                  .f(&Light2D::depth, "depth", "2D+: offset along the depth axis from the layer's z", "m", -1e6, 1e6)
                  .f(&Light2D::dir_depth, "dir_depth", "2D+: depth component of dir (> 0 = into the scene)", nullptr,
                     -1e6, 1e6)
                  .f(&Light2D::radius, "radius", "2D+: source size, bigger = softer shadows", "m", 0.0, 1e3)
                  .f(&Light2D::casts_shadows, "casts_shadows", "2D+: whether this light casts shadows")
                  .done());
  v.push_back(Builder<LightMap2D>("LightMap2D",
                                  "2D+ light map: how the entity blocks light along the depth axis.",
                                  &Entity::light_map)
                  .f(&LightMap2D::transmit, "transmit", "light let through (0 = solid, 1 = empty, colored = glass)",
                     nullptr, 0.0, 1.0)
                  .f(&LightMap2D::depth_near, "depth_near", "start inside the layer slab (0 = camera side)", nullptr,
                     0.0, 1.0)
                  .f(&LightMap2D::depth_far, "depth_far", "end inside the layer slab (1 = far side)", nullptr, 0.0, 1.0)
                  .done());
  v.push_back(Builder<Mirror2D>("Mirror2D", "Mirror for 2D light.", &Entity::mirror)
                  .f(&Mirror2D::albedo, "albedo", "reflectance (linear RGB)", nullptr, 0.0, 1.0)
                  .f(&Mirror2D::roughness, "roughness", "surface roughness", nullptr, 0.0, 1.0)
                  .f(&Mirror2D::a, "a", "segment start, local", "m", -1e6, 1e6)
                  .f(&Mirror2D::b, "b", "segment end, local", "m", -1e6, 1e6)
                  .f(&Mirror2D::curvature, "curvature", "1/radius; 0 = flat, > 0 convex, < 0 concave", "1/m", -1e6, 1e6)
                  .f(&Mirror2D::polygon, "polygon", "local outline, CCW; non-empty replaces the segment", "m", -1e6, 1e6)
                  .done());
  v.push_back(Builder<RigidBody2D>("RigidBody2D", "2D physics body.", &Entity::body)
                  .e(&RigidBody2D::type, "type", "body type",
                     {{"static", BodyType::Static}, {"dynamic", BodyType::Dynamic}, {"kinematic", BodyType::Kinematic}})
                  .f(&RigidBody2D::mass, "mass", "mass", "kg", 0.0, 1e9)
                  .f(&RigidBody2D::gravity_scale, "gravity_scale", "gravity multiplier", nullptr, -1e3, 1e3)
                  .f(&RigidBody2D::linear_damping, "linear_damping", "linear velocity damping", "1/s", 0.0, 1e3)
                  .f(&RigidBody2D::angular_damping, "angular_damping", "angular velocity damping", "1/s", 0.0, 1e3)
                  .f(&RigidBody2D::fixed_rotation, "fixed_rotation", "never rotates")
                  .f(&RigidBody2D::bullet, "bullet", "continuous collision for fast bodies")
                  .f(&RigidBody2D::velocity, "velocity", "initial linear velocity", "m/s", -1e6, 1e6)
                  .f(&RigidBody2D::angular_velocity, "angular_velocity", "initial angular velocity", "rad/s", -1e6, 1e6)
                  .done());
  v.push_back(Builder<Script>("Script", "Luau behaviour script attached to the entity.", &Entity::script)
                  .f(&Script::file, "file", "project-relative .luau file")
                  .done());
  v.push_back(Builder<Sprite>("Sprite", "Textured quad.", &Entity::sprite)
                  .f(&Sprite::image, "image", "project-relative image path")
                  .f(&Sprite::tint, "tint", "RGBA multiplier (linear)", nullptr, 0.0, 1e3)
                  .f(&Sprite::size, "size", "size in the world", "m", 0.0, 1e6)
                  .done());
  v.push_back(Builder<Transform2D>("Transform2D", "Position, rotation, scale relative to the parent.",
                                   &Entity::transform)
                  .f(&Transform2D::pos, "pos", "position relative to parent (X right, Y up)", "m", -1e9, 1e9)
                  .f(&Transform2D::rot, "rot", "rotation, counter-clockwise", "rad", -1e6, 1e6)
                  .f(&Transform2D::scale, "scale", "scale factors", nullptr, -1e6, 1e6)
                  .f(&Transform2D::layer, "layer", "draw order (higher = in front)", nullptr, -100000.0, 100000.0)
                  .done());
  // ---- Text and UI (engine/text, engine/ui) ----
  const std::vector<std::pair<const char*, TextAlign>> aligns{
      {"left", TextAlign::Left}, {"center", TextAlign::Center}, {"right", TextAlign::Right}};
  const std::vector<std::pair<const char*, TextVAlign>> valigns{
      {"top", TextVAlign::Top}, {"middle", TextVAlign::Middle}, {"bottom", TextVAlign::Bottom}};
  v.push_back(Builder<Text>("Text", "World-space text at the entity (SDF font: sharp at any zoom).", &Entity::text)
                  .f(&Text::text, "text", "UTF-8 text; a newline breaks the line (Latin, Cyrillic)")
                  .f(&Text::font, "font", "empty = default (Inter) or a project .ttf/.otf")
                  .f(&Text::size, "size", "em size", "m", 0.001, 1e4)
                  .f(&Text::color, "color", "RGBA (linear)", nullptr, 0.0, 1e3)
                  .e(&Text::align, "align", "horizontal alignment around the entity position", aligns)
                  .e(&Text::valign, "valign", "vertical alignment around the entity position", valigns)
                  .f(&Text::wrap_width, "wrap_width", "line width for wrapping; 0 = none", "m", 0.0, 1e6)
                  .done());
  v.push_back(Builder<UiButton>("UiButton",
                                "Clickable UI button (needs UiRect); scripts get kinex.UiClick(id, name).",
                                &Entity::ui_button)
                  .f(&UiButton::text, "text", "label")
                  .f(&UiButton::font, "font", "empty = default (Inter) or a project .ttf/.otf")
                  .f(&UiButton::size, "size", "label em size", "px", 1.0, 1000.0)
                  .f(&UiButton::text_color, "text_color", "label RGBA", nullptr, 0.0, 1e3)
                  .f(&UiButton::color, "color", "background RGBA (normal)", nullptr, 0.0, 1e3)
                  .f(&UiButton::hover_color, "hover_color", "background RGBA under the mouse", nullptr, 0.0, 1e3)
                  .f(&UiButton::pressed_color, "pressed_color", "background RGBA while held", nullptr, 0.0, 1e3)
                  .f(&UiButton::disabled_color, "disabled_color", "background RGBA when disabled", nullptr, 0.0, 1e3)
                  .f(&UiButton::disabled, "disabled", "ignores clicks, drawn with disabled_color")
                  .done());
  v.push_back(Builder<UiLayout>("UiLayout", "Stacks the UI children of this element (vertical or horizontal).",
                                &Entity::ui_layout)
                  .e(&UiLayout::direction, "direction", "stack direction",
                     {{"vertical", UiLayout::Vertical}, {"horizontal", UiLayout::Horizontal}})
                  .f(&UiLayout::spacing, "spacing", "gap between children", "px", 0.0, 1e5)
                  .f(&UiLayout::padding, "padding", "inner margin: left, top, right, bottom", "px", 0.0, 1e5)
                  .done());
  v.push_back(Builder<UiPanel>("UiPanel", "Filled UI rectangle (needs UiRect).", &Entity::ui_panel)
                  .f(&UiPanel::color, "color", "RGBA", nullptr, 0.0, 1e3)
                  .done());
  v.push_back(Builder<UiRect>("UiRect",
                              "Screen-space rectangle of a UI element, relative to the parent UiRect or the screen "
                              "(pixels, origin top-left, Y down): pos = parent.pos + anchor*parent.size + offset - "
                              "pivot*size.",
                              &Entity::ui_rect)
                  .f(&UiRect::anchor, "anchor", "point of the parent rect, 0..1 (0,0 top-left; 1,1 bottom-right)",
                     nullptr, -10.0, 10.0)
                  .f(&UiRect::pivot, "pivot", "point of this rect put at the anchor, 0..1", nullptr, -10.0, 10.0)
                  .f(&UiRect::offset, "offset", "shift from the anchor", "px", -1e6, 1e6)
                  .f(&UiRect::size, "size", "width, height; 0 = fill the parent on that axis", "px", 0.0, 1e6)
                  .f(&UiRect::visible, "visible", "false hides it and its children")
                  .done());
  v.push_back(Builder<UiText>("UiText", "UI text inside the element's UiRect.", &Entity::ui_text)
                  .f(&UiText::text, "text", "UTF-8 text; a newline breaks the line")
                  .f(&UiText::font, "font", "empty = default (Inter) or a project .ttf/.otf")
                  .f(&UiText::size, "size", "em size", "px", 1.0, 1000.0)
                  .f(&UiText::color, "color", "RGBA", nullptr, 0.0, 1e3)
                  .e(&UiText::align, "align", "horizontal alignment in the rect", aligns)
                  .e(&UiText::valign, "valign", "vertical alignment in the rect", valigns)
                  .f(&UiText::wrap, "wrap", "wrap lines at the rect width")
                  .done());
  // ---- 3D physics (engine/physics3d) ----
  v.push_back(Builder<Collider3D>("Collider3D",
                                  "Collision shape for 3D physics. Without a RigidBody3D here or on a parent it is "
                                  "static; below a parent with one it is a part of that body.",
                                  &Entity::collider3)
                  .e(&Collider3D::shape, "shape", "shape kind (mesh, heightfield: static or kinematic bodies only)",
                     {{"box", ColliderShape3::Box}, {"sphere", ColliderShape3::Sphere},
                      {"capsule", ColliderShape3::Capsule}, {"cylinder", ColliderShape3::Cylinder},
                      {"hull", ColliderShape3::Hull}, {"mesh", ColliderShape3::Mesh},
                      {"heightfield", ColliderShape3::HeightField}})
                  .f(&Collider3D::half, "half", "box half extents", "m", 0.0, 1e6)
                  .f(&Collider3D::radius, "radius", "sphere, capsule, cylinder radius", "m", 0.0, 1e6)
                  .f(&Collider3D::half_height, "half_height",
                     "along Y: capsule: half of the straight part; cylinder: half of the height", "m", 0.0, 1e6)
                  .f(&Collider3D::friction, "friction", "Coulomb friction", nullptr, 0.0, 100.0)
                  .f(&Collider3D::restitution, "restitution", "bounciness (0 = none, 1 = perfect)", nullptr, 0.0, 10.0)
                  .f(&Collider3D::density, "density", "mass per volume (water 1000)", "kg/m^3", 0.0, 1e9)
                  .f(&Collider3D::sensor, "sensor", "trigger only: reports touches, no collision response")
                  .f(&Collider3D::points, "points", "hull: point cloud (at most 32 corners are kept); mesh: vertices",
                     "m", -1e6, 1e6)
                  .f(&Collider3D::indices, "indices", "mesh: 3 per triangle, counter-clockwise from outside")
                  .f(&Collider3D::heights, "heights", "heightfield: columns * rows samples, z row by z row, centered",
                     "m", -1e6, 1e6)
                  .f(&Collider3D::columns, "columns", "heightfield: samples along x", nullptr, 0.0, 16384.0)
                  .f(&Collider3D::rows, "rows", "heightfield: samples along z", nullptr, 0.0, 16384.0)
                  .f(&Collider3D::cell, "cell", "heightfield: distance between samples", "m", 0.0, 1e6)
                  .done());
  v.push_back(Builder<RigidBody3D>("RigidBody3D", "3D physics body.", &Entity::body3)
                  .e(&RigidBody3D::type, "type", "body type",
                     {{"static", BodyType::Static}, {"dynamic", BodyType::Dynamic}, {"kinematic", BodyType::Kinematic}})
                  .f(&RigidBody3D::mass, "mass", "mass of the whole body; 0 = from the colliders' density", "kg", 0.0, 1e9)
                  .f(&RigidBody3D::gravity_scale, "gravity_scale", "gravity multiplier", nullptr, -1e3, 1e3)
                  .f(&RigidBody3D::linear_damping, "linear_damping", "linear velocity damping", "1/s", 0.0, 1e3)
                  .f(&RigidBody3D::angular_damping, "angular_damping", "angular velocity damping", "1/s", 0.0, 1e3)
                  .f(&RigidBody3D::fixed_rotation, "fixed_rotation", "never rotates")
                  .f(&RigidBody3D::bullet, "bullet", "continuous collision against moving bodies too")
                  .f(&RigidBody3D::velocity, "velocity", "initial velocity of the center of mass", "m/s", -1e3, 1e3)
                  .f(&RigidBody3D::angular_velocity, "angular_velocity", "initial angular velocity, world axes", "rad/s",
                     -1e3, 1e3)
                  .done());
  v.push_back(Builder<Transform3D>("Transform3D", "3D position, rotation, scale relative to the parent.",
                                   &Entity::transform3)
                  .f(&Transform3D::pos, "pos", "position relative to parent (X right, Y up, right-handed)", "m", -1e9, 1e9)
                  .f(&Transform3D::rot, "rot", "rotation, quaternion x, y, z, w (normalized on use)", nullptr, -1e6, 1e6)
                  .f(&Transform3D::scale, "scale", "scale factors along the entity's own axes", nullptr, -1e6, 1e6)
                  .done());
  std::sort(v.begin(), v.end(), [](const ComponentType& a, const ComponentType& b) { return a.name < b.name; });
  return v;  // sorted by name
}

const std::vector<ComponentType>& types() {
  static const std::vector<ComponentType> t = build_types();
  return t;
}

const ComponentType* find_type(std::string_view name) {
  for (const auto& t : types())
    if (t.name == name) return &t;
  return nullptr;
}

}  // namespace

const std::vector<std::string>& component_names() {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> n;
    for (const auto& t : types()) n.push_back(t.name);
    return n;
  }();
  return names;
}

const json& components_schema() {
  static const json schema = [] {
    json props = json::object();
    for (const auto& t : types()) props[t.name] = t.schema;
    return json{{"type", "object"},
                {"description", "components by name; a field object merges into the component, null removes it"},
                {"properties", props},
                {"additionalProperties", false}};
  }();
  return schema;
}

json components_to_json(const Entity& e) {
  json out = json::object();
  for (const auto& t : types()) {
    const void* c = t.get(e);
    if (!c) continue;
    json obj = json::object();
    for (const auto& f : t.fields) obj[f.name] = f.get(c);
    out[t.name] = std::move(obj);
  }
  return out;
}

bool apply_components_json(Entity& e, const json& comps, std::string& error) {
  if (!validate_schema(components_schema(), comps, error, "components")) return false;
  Entity tmp = e;
  for (auto it = comps.begin(); it != comps.end(); ++it) {
    const ComponentType* t = find_type(it.key());
    if (!t) {  // unreachable after validation; keep the guard
      error = "components." + it.key() + ": unknown component";
      return false;
    }
    if (it->is_null()) {
      t->remove(tmp);
      continue;
    }
    void* c = t->ensure(tmp);
    for (const auto& f : t->fields) {
      auto fv = it->find(f.name);
      if (fv == it->end()) continue;
      std::string why;
      if (!f.set(c, *fv, why)) {
        error = "components." + t->name + "." + f.name + ": " + why;
        return false;
      }
    }
  }
  e = std::move(tmp);
  return true;
}

bool has_component(const Entity& e, std::string_view name) {
  const ComponentType* t = find_type(name);
  return t && t->get(e) != nullptr;
}

}  // namespace d3
