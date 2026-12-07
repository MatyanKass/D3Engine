// MCP runtime: screenshot / playtest_step / predict on the MCP session. See mcp_runtime.h.
#include "runtime/mcp_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <utility>

#include "core/log.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "render2d/image_io.h"
#include "scene/project.h"
#include "scene/scene.h"

namespace d3 {

using nlohmann::json;

namespace {

constexpr std::size_t kMaxListed = 32;  // bodies/contacts spelled out in a reply

std::string fmt(const char* f, double a, double b) {
  char buf[64];
  std::snprintf(buf, sizeof buf, f, a, b);
  return buf;
}

std::string name_of(const Scene& s, EntityId id) {
  const Entity* e = s.find(id);
  return e ? e->name : std::string("?");
}

json v2(vec2 v) { return json::array({std::round(v.x * 1000.0) / 1000.0, std::round(v.y * 1000.0) / 1000.0}); }

double hz_of(const Context& ctx) {
  return ctx.project && ctx.project->physics_hz > 0.0 ? ctx.project->physics_hz : 60.0;
}

// Dynamic and kinematic bodies (the ones that can move), id order.
std::vector<EntityId> moving_bodies(const Scene& s) {
  std::vector<EntityId> out;
  for (const auto& [id, e] : s.entities())
    if (e.body && e.body->type != BodyType::Static && e.collider) out.push_back(id);
  return out;
}

}  // namespace

Result McpRuntime::ensure_sim(Context& ctx) {
  if (!ctx.scene || !ctx.project || ctx.project->dir.empty())
    return Result::failure("NoProject", "no project is open; call project_create or project_open first");
  if (sim_ && epoch_ == ctx.scene_epoch) return Result::success();
  if (sim_) sim_->detach();
  sim_.reset();
  auto sim = std::make_unique<Sim>();
  std::string err;
  if (!sim->attach(ctx, err)) return Result::failure("SimulationError", "cannot start the simulation: " + err);
  sim_ = std::move(sim);
  epoch_ = ctx.scene_epoch;
  return Result::success();
}

void McpRuntime::before_call(Context& ctx) {
  if (ctx.project && !ctx.project->dir.empty()) {
    const Result r = ensure_sim(ctx);
    if (!r.ok) Log::warn("mcp runtime: {}", r.error_text);
  }
}

Result McpRuntime::screenshot_png(Context& ctx, const json& args, std::vector<std::uint8_t>& png) {
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  ShotOptions opt;
  opt.width = args.value("width", 960);
  opt.height = args.value("height", 540);
  opt.light = light_;
  FrameOptions fo;
  if (args.contains("camera")) {
    fo.camera = args["camera"].get<EntityId>();
    const Entity* cam = ctx.scene->find(fo.camera);
    if (!cam || !cam->camera)
      return Result::failure("NotFound", "entity " + std::to_string(fo.camera) + " has no Camera2D");
  }
  if (args.contains("region")) {
    const json& r = args["region"];
    fo.use_region = true;
    fo.region_min = {r["min"][0].get<float>(), r["min"][1].get<float>()};
    fo.region_max = {r["max"][0].get<float>(), r["max"][1].get<float>()};
    if (!(fo.region_max.x > fo.region_min.x && fo.region_max.y > fo.region_min.y))
      return Result::failure("InvalidParams", "region: max must be greater than min on both axes");
  }
  fo.grid = args.value("grid", false);
  fo.labels = args.value("labels", false);

  const std::filesystem::path root = ctx.project && !ctx.project->dir.empty() ? ctx.project->dir : ctx.fs_root;
  ShotResult shot;
  std::string err;
  if (!shooter_.shoot(*ctx.scene, root, opt, fo, shot, err)) return Result::failure("RenderError", err);
  png = encode_png(shot.rgba, shot.width, shot.height);

  json value{{"width", shot.width}, {"height", shot.height}, {"light", shot.light_backend}};
  if (!shot.light_error.empty()) value["light_error"] = shot.light_error;
  if (fo.labels) {  // the markers in the picture, spelled out
    std::string legend = "Markers (yellow dots) at entity origins:\n";
    std::size_t n = 0;
    for (const auto& [id, e] : ctx.scene->entities()) {
      if (++n > 200) {
        legend += "... (" + std::to_string(ctx.scene->size() - 200) + " more)\n";
        break;
      }
      const Transform2D w = ctx.scene->world_transform(id);
      legend += std::to_string(id) + " '" + e.name + "' at " + fmt("(%.2f, %.2f) m", w.pos.x, w.pos.y) + "\n";
    }
    value["text"] = legend;
  }
  return Result::success(std::move(value));
}

Result McpRuntime::step(Context& ctx, int n) {
  if (n < 1 || n > 36000) return Result::failure("InvalidParams", "steps must be 1..36000");
  if (Result r = ensure_sim(ctx); !r.ok) return r;
  const double dt = 1.0 / hz_of(ctx);
  const std::size_t errors_before = sim_->scripts().errors().size();
  std::vector<std::pair<std::uint64_t, Contact2>> contacts;
  for (int i = 0; i < n; ++i) {
    for (const Contact2& c : sim_->step(dt))
      if (contacts.size() < kMaxListed) contacts.push_back({sim_->steps(), c});
  }
  const Scene& scene = *ctx.scene;
  const double world_time = double(sim_->steps()) * dt;

  std::string text = "Advanced " + std::to_string(n) + " steps (" + fmt("%.3f s", n * dt, 0) +
                     "); world time " + fmt("%.3f s", world_time, 0) + " (" + std::to_string(sim_->steps()) +
                     " steps).\n";
  json bodies = json::array();
  std::size_t moving = 0;
  for (EntityId id : moving_bodies(scene)) {
    vec2 pos{}, vel{};
    float rot = 0.0f;
    if (!sim_->physics().body_state(id, pos, rot, vel)) continue;
    const float speed = std::sqrt(vel.x * vel.x + vel.y * vel.y);
    if (bodies.size() < kMaxListed)
      bodies.push_back(json{{"id", id}, {"name", name_of(scene, id)}, {"pos", v2(pos)}, {"vel", v2(vel)},
                            {"resting", speed < 0.05f}});
    if (speed >= 0.05f) ++moving;
  }
  text += "Bodies: " + std::to_string(bodies.size()) + " movable, " + std::to_string(moving) + " still moving.\n";
  for (const json& b : bodies) {
    text += "  " + std::to_string(b["id"].get<EntityId>()) + " '" + b["name"].get<std::string>() + "' at " +
            fmt("(%.2f, %.2f) m", b["pos"][0].get<double>(), b["pos"][1].get<double>()) + ", v " +
            fmt("(%.2f, %.2f) m/s", b["vel"][0].get<double>(), b["vel"][1].get<double>()) +
            (b["resting"].get<bool>() ? " (resting)" : "") + "\n";
  }
  json cj = json::array();
  for (const auto& [at, c] : contacts) {
    cj.push_back(json{{"step", at}, {"a", c.a}, {"b", c.b}, {"sensor", c.sensor}});
    text += "  step " + std::to_string(at) + ": '" + name_of(scene, c.a) + "' " +
            (c.sensor ? "entered sensor of " : "touched ") + "'" + name_of(scene, c.b) + "'\n";
  }
  if (contacts.empty()) text += "No new contacts.\n";
  json errs = json::array();
  const auto& all = sim_->scripts().errors();
  for (std::size_t i = errors_before; i < all.size(); ++i) errs.push_back(all[i].text());
  text += errs.empty() ? "Script errors: none.\n" : "Script errors:\n";
  for (const json& e : errs) text += "  " + e.get<std::string>() + "\n";

  return Result::success(json{{"text", text},
                              {"steps", n},
                              {"total_steps", sim_->steps()},
                              {"time_s", world_time},
                              {"bodies", bodies},
                              {"contacts", cj},
                              {"script_errors", errs}});
}

Result McpRuntime::predict(Context& ctx, int n) {
  if (n < 1 || n > 36000) return Result::failure("InvalidParams", "steps must be 1..36000");
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  if (ctx.project && !ctx.project->dir.empty())
    if (Result r = ensure_sim(ctx); !r.ok) return r;

  // A private copy: scene, physics world, gravity and the live motion of every body.
  Scene copy = *ctx.scene;
  // Same backend as the live world, so the forecast and the playtest agree on the rules.
  register_builtin_physics_backends();
  std::string err;
  const std::string backend = sim_ ? std::string(sim_->physics().backend_name())
                                   : (ctx.project ? ctx.project->physics_backend : std::string());
  auto physics = make_physics(backend, err);
  if (!physics) return Result::failure("SimulationError", err);
  if (sim_) physics->set_gravity(sim_->physics().gravity());
  if (!physics->build(copy, err)) return Result::failure("SimulationError", err);
  if (sim_) {
    for (const auto& [id, e] : copy.entities()) {
      vec2 vel{};
      float ang = 0.0f;
      if (sim_->physics().motion(id, vel, ang)) physics->set_motion(id, vel, ang);
    }
  }

  const double dt = 1.0 / hz_of(ctx);
  const std::vector<EntityId> bodies = moving_bodies(copy);
  std::map<EntityId, vec2> start;
  std::map<EntityId, json> path;
  for (EntityId id : bodies) {
    vec2 p{}, v{};
    float r = 0.0f;
    if (physics->body_state(id, p, r, v)) {
      start[id] = p;
      path[id] = json::array({v2(p)});
    }
  }
  const int every = std::max(1, n / 8);
  std::set<std::pair<EntityId, EntityId>> seen;
  json contacts = json::array();
  for (int i = 1; i <= n; ++i) {
    physics->step(dt);
    for (const Contact2& c : physics->take_contacts()) {
      const auto key = std::minmax(c.a, c.b);
      if (!seen.insert({key.first, key.second}).second || contacts.size() >= kMaxListed) continue;
      contacts.push_back(json{{"step", i},
                              {"time_s", i * dt},
                              {"a", c.a},
                              {"a_name", name_of(copy, c.a)},
                              {"b", c.b},
                              {"b_name", name_of(copy, c.b)},
                              {"sensor", c.sensor}});
    }
    if (i % every == 0 || i == n) {
      for (auto& [id, pts] : path) {
        vec2 p{}, v{};
        float r = 0.0f;
        if (physics->body_state(id, p, r, v)) pts.push_back(v2(p));
      }
    }
  }

  std::string text = "Prediction for " + std::to_string(n) + " steps (" + fmt("%.3f s", n * dt, 0) +
                     ") on a copy of the world; the scene is unchanged. Physics only (scripts do not run).\n";
  json out = json::array();
  for (EntityId id : bodies) {
    vec2 p{}, v{};
    float r = 0.0f;
    if (!physics->body_state(id, p, r, v) || !start.count(id)) continue;
    const vec2 s = start[id];
    const float moved = std::sqrt((p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y));
    const bool rest = std::sqrt(v.x * v.x + v.y * v.y) < 0.05f;
    if (out.size() < kMaxListed) {
      out.push_back(json{{"id", id},
                         {"name", name_of(copy, id)},
                         {"start", v2(s)},
                         {"end", v2(p)},
                         {"moved_m", std::round(moved * 1000.0) / 1000.0},
                         {"end_velocity", v2(v)},
                         {"at_rest", rest},
                         {"path", path[id]}});
      text += "  " + std::to_string(id) + " '" + name_of(copy, id) + "': " +
              fmt("(%.2f, %.2f)", s.x, s.y) + " -> " + fmt("(%.2f, %.2f) m", p.x, p.y) + ", moved " +
              fmt("%.2f m", moved, 0) +
              (rest ? ", at rest" : ", still moving") + "\n";
    }
  }
  if (out.empty()) text += "Nothing can move (no dynamic bodies).\n";
  for (const json& c : contacts)
    text += "  t=" + fmt("%.2f s", c["time_s"].get<double>(), 0) + ": '" + c["a_name"].get<std::string>() + "' " +
            (c["sensor"].get<bool>() ? "enters sensor of " : "touches ") + "'" + c["b_name"].get<std::string>() +
            "'\n";
  if (contacts.empty()) text += "No contacts begin.\n";
  return Result::success(json{{"text", text}, {"steps", n}, {"bodies", out}, {"contacts", contacts}});
}

}  // namespace d3
