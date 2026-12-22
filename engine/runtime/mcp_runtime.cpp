// MCP runtime: screenshot / playtest_step / predict on the MCP session. See mcp_runtime.h.
#include "runtime/mcp_runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <utility>

#include "commands/journal.h"
#include "core/log.h"
#include "core/paths.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "render2d/image_io.h"
#include "runtime/report3d.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "splash/splash.h"
#include "splash/splash_draw.h"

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
  sim->set_script_budget_ms(script_budget_ms_);
  std::string err;
  // Remember the scene: the simulation and the scripts change it in place, outside undo.
  start_scene_ = *ctx.scene;
  start_seq_ = ctx.journal ? ctx.journal->last_seq() : 0;
  if (!sim->attach(ctx, err)) return Result::failure("SimulationError", "cannot start the simulation: " + err);
  sim_ = std::move(sim);
  epoch_ = ctx.scene_epoch;
  return Result::success();
}

void McpRuntime::before_call(Context& ctx) {
  // Nothing starts here (starting runs project scripts). Only a simulation of a
  // scene the session has replaced is dropped, so ctx.physics never points at it.
  if (sim_ && epoch_ != ctx.scene_epoch) {
    sim_->detach();
    sim_.reset();
  }
  if (!sim_) sync_edited_files(ctx);  // not during a playtest: the scene is the simulation's then
  // Commands that paint sprites on the CPU (light2p.*) read project images through this.
  if (!ctx.image_loader) {
    Context* c = &ctx;
    ctx.image_loader = [c](const std::string& image, int& w, int& h, std::vector<std::uint8_t>& rgba) {
      if (!c->project || c->project->dir.empty()) return false;
      std::filesystem::path full;
      std::string err;
      return resolve_inside(c->project->dir, image, full, err) && load_image_rgba8(full, w, h, rgba, err);
    };
  }
}

// Spec 4.11: an edit of a scene file made outside the engine becomes commands by author
// "file". Only entities whose file changed are taken, so unsaved edits of the others stay.
void McpRuntime::sync_edited_files(Context& ctx) {
  namespace fs = std::filesystem;
  if (!ctx.scene || !ctx.project || ctx.project->dir.empty() || !ctx.registry) return;
  const fs::path dir = ctx.project->dir / ctx.project->main_scene;
  std::map<std::string, std::pair<std::uintmax_t, long long>> now;
  std::error_code ec;
  const auto note = [&](const fs::path& f, const std::string& key) {
    const auto size = fs::file_size(f, ec);
    if (ec) return;
    const auto time = fs::last_write_time(f, ec);
    if (ec) return;
    now[key] = {size, static_cast<long long>(time.time_since_epoch().count())};
  };
  note(dir / "layers.json", "layers");
  for (const auto& f : fs::directory_iterator(dir / "entities", ec)) {
    const std::string stem = f.path().stem().string();
    if (f.path().extension() == ".json" && !stem.empty() && stem.find_first_not_of("0123456789") == std::string::npos &&
        stem.size() < 19)
      note(f.path(), stem);
  }
  const bool first = files_dir_ != dir;  // a project was just opened: its files are what was loaded
  nlohmann::json ids = nlohmann::json::array();
  bool layers = false;
  if (!first) {
    const auto differs = [&](const std::string& key) {
      const auto a = files_seen_.find(key), b = now.find(key);
      return (a == files_seen_.end()) != (b == now.end()) || (a != files_seen_.end() && a->second != b->second);
    };
    std::set<std::string> keys;
    for (const auto& [k, v] : files_seen_) keys.insert(k);
    for (const auto& [k, v] : now) keys.insert(k);
    for (const std::string& k : keys) {
      if (!differs(k)) continue;
      if (k == "layers") layers = true;
      else ids.push_back(std::stoull(k));
    }
  }
  files_dir_ = dir;
  files_seen_ = std::move(now);
  if (ids.empty() && !layers) return;
  const Result r = ctx.registry->call(ctx, "project.sync_files", nlohmann::json{{"ids", ids}, {"layers", layers}}, Author::File);
  if (!r.ok) Log::warn("scene files changed on disk but could not be applied: {}", r.error_text);
  else if (r.value.value("created", 0) + r.value.value("changed", 0) + r.value.value("deleted", 0) > 0 ||
           r.value.value("layers_changed", false))
    Log::info("scene files edited outside the engine were applied: {}", r.value.dump());
}

Result McpRuntime::reset(Context& ctx) {
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  if (!sim_) return Result::success(json{{"was_running", false}, {"restored", 0}});
  const std::uint64_t steps = sim_->steps();
  sim_->detach();
  sim_.reset();
  // Like "Stop" in an editor's play mode: everything that happened since the playtest
  // started is discarded - body poses, what scripts changed, and edits made meanwhile.
  *ctx.scene = std::move(start_scene_);
  start_scene_ = Scene{};
  const std::size_t edits = ctx.journal ? ctx.journal->drop_history_after(start_seq_) : 0;
  return Result::success(json{{"was_running", true}, {"steps_discarded", steps}, {"edits_discarded", edits}});
}

Result McpRuntime::ensure_simulation(Context& ctx) {
  if (!ctx.scene || !ctx.project || ctx.project->dir.empty()) return Result::success();  // the command says so
  return ensure_sim(ctx);
}

Result McpRuntime::screenshot_png(Context& ctx, const json& args, std::vector<std::uint8_t>& png) {
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  ShotOptions opt;
  opt.width = args.value("width", 960);
  opt.height = args.value("height", 540);
  opt.light = light_;
  if (args.contains("splash")) {  // a frame of the "Made with Kinex" splash
    splash::Settings s;
    std::string err;
    if (ctx.project && ctx.project->splash.is_object() && !splash::apply_json(ctx.project->splash, s, err))
      return Result::failure("InvalidParams", "the project's splash settings: " + err);
    json over = args["splash"];
    const double t = over["time"].get<double>();
    over.erase("time");
    if (!splash::apply_json(over, s, err)) return Result::failure("InvalidParams", err);
    const std::filesystem::path root = ctx.project && !ctx.project->dir.empty() ? ctx.project->dir : ctx.fs_root;
    ShotResult shot;
    splash::FrameInfo info;
    if (!splash::shoot(shooter_, s, t, root, opt, shot, err, &info)) return Result::failure("RenderError", err);
    png = encode_png(shot.rgba, shot.width, shot.height);
    json value{{"width", shot.width}, {"height", shot.height}, {"light", shot.light_backend},
               {"splash", {{"style", s.style}, {"time", t}, {"duration", splash::duration(s)},
                           {"demo_line", info.demo_line}, {"real_light", info.light}}}};
    if (!info.light_error.empty()) value["light_error"] = info.light_error;
    return Result::success(std::move(value));
  }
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
  fo.physics = ctx.physics;
  fo.cells = ctx.cells;

  const std::filesystem::path root = ctx.project && !ctx.project->dir.empty() ? ctx.project->dir : ctx.fs_root;
  ShotResult shot;
  std::string err;
  if (!shooter_.shoot(*ctx.scene, root, opt, fo, shot, err)) return Result::failure("RenderError", err);
  png = encode_png(shot.rgba, shot.width, shot.height);

  json value{{"width", shot.width}, {"height", shot.height}, {"light", shot.light_backend}};
  if (!shot.light_error.empty()) value["light_error"] = shot.light_error;
  if (fo.labels) {  // the markers in the picture, spelled out
    std::string legend = "Markers (yellow dots, each labelled with its id and name) at entity origins:\n";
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
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  const auto elapsed_ms = [&] { return std::chrono::duration<double, std::milli>(clk::now() - t0).count(); };
  // Counted from before the simulation starts and scripts (re)load, so their top
  // level is covered by the report too.
  const Sim* sim_before = sim_.get();
  if (Result r = ensure_sim(ctx); !r.ok) return r;
  const bool fresh = sim_.get() != sim_before;
  const std::uint64_t errors_before = fresh ? 0 : sim_->scripts().errors_total();
  const std::uint64_t trips_before = fresh ? 0 : sim_->scripts().budget_trips();
  // The loop below stops between steps once the call budget is spent. Scripts get
  // one script budget on top, so a step that began in time ends normally (cutting a
  // script is what breaks determinism) while many slow scripts still cannot stretch
  // the last step without bound.
  sim_->scripts().set_deadline_in_ms(call_budget_ms_ + script_budget_ms_);
  // Scripts follow the scene and the files: new Script components, deleted
  // entities and edited .luau files take effect here, once per call.
  const Sim::ScriptSync sync = fresh ? Sim::ScriptSync{} : sim_->sync_scripts();

  const double dt = 1.0 / hz_of(ctx);
  std::vector<std::pair<std::uint64_t, Contact2>> contacts;
  int done = 0;
  bool out_of_time = false;
  for (int i = 0; i < n; ++i) {
    if (i > 0 && elapsed_ms() > call_budget_ms_) {
      out_of_time = true;
      break;
    }
    for (const Contact2& c : sim_->step(dt))
      if (contacts.size() < kMaxListed) contacts.push_back({sim_->steps(), c});
    ++done;
  }
  sim_->scripts().set_deadline_in_ms(-1.0);
  const std::uint64_t script_cuts = sim_->scripts().budget_trips() - trips_before;
  const Scene& scene = *ctx.scene;
  const double world_time = double(sim_->steps()) * dt;

  std::string text = "Advanced " + std::to_string(done) + " steps (" + fmt("%.3f s", done * dt, 0) +
                     "); world time " + fmt("%.3f s", world_time, 0) + " (" + std::to_string(sim_->steps()) +
                     " steps).\n";
  std::string stop_reason;
  if (out_of_time) {
    stop_reason = "time budget exceeded: the call may take " + fmt("%.1f s", call_budget_ms_ / 1000.0, 0) +
                  " of real time";
    text += "STOPPED EARLY after " + std::to_string(done) + " of " + std::to_string(n) + " steps (" + stop_reason +
            "). The world is exactly " + std::to_string(done) +
            " steps further; call playtest_step again for the rest, with fewer steps per call.\n";
  }
  if (script_cuts > 0)
    text += "BUDGET EXCEEDED: a script was cut off by its time limit " + std::to_string(script_cuts) +
            " time(s) (see Script errors). Where it was cut depends on this machine's speed, so this run is NOT "
            "deterministic and may not repeat; fix the script (no long loops in one call) before trusting results.\n";
  if (sync.changed())
    text += "Scripts synced with the scene and files: " + std::to_string(sync.loaded) + " loaded, " +
            std::to_string(sync.reloaded) + " reloaded (state reset), " + std::to_string(sync.unloaded) +
            " unloaded.\n";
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
  Report3 r3;
  if (sim_->physics3d()) r3 = report_moving3(*sim_->physics3d(), scene, kMaxListed);
  text += r3.text;
  json cj = json::array();
  for (const auto& [at, c] : contacts) {
    cj.push_back(json{{"step", at}, {"a", c.a}, {"b", c.b}, {"sensor", c.sensor}});
    text += "  step " + std::to_string(at) + ": '" + name_of(scene, c.a) + "' " +
            (c.sensor ? "entered sensor of " : "touched ") + "'" + name_of(scene, c.b) + "'\n";
  }
  if (contacts.empty()) text += "No new contacts.\n";
  json errs = json::array();
  const auto& all = sim_->scripts().errors();  // the newest ones; older errors of a noisy run are dropped
  const std::uint64_t new_errors = sim_->scripts().errors_total() - errors_before;
  const std::size_t shown = static_cast<std::size_t>(std::min<std::uint64_t>({new_errors, all.size(), kMaxListed}));
  for (std::size_t i = all.size() - shown; i < all.size(); ++i) errs.push_back(all[i].text());
  text += errs.empty() ? "Script errors: none.\n"
                       : "Script errors (" + std::to_string(new_errors) + " in this call" +
                             (new_errors > shown ? ", the last " + std::to_string(shown) + " shown" : "") + "):\n";
  for (const json& e : errs) text += "  " + e.get<std::string>() + "\n";

  json value{{"text", text},
             {"steps", done},
             {"requested_steps", n},
             {"stopped_early", out_of_time},
             {"deterministic", script_cuts == 0},
             {"script_budget_exceeded", script_cuts},
             {"script_error_count", new_errors},
             {"scripts_synced", {{"loaded", sync.loaded}, {"reloaded", sync.reloaded}, {"unloaded", sync.unloaded}}}};
  if (out_of_time) value["stop_reason"] = stop_reason;
  value.update(json{{"total_steps", sim_->steps()},
                              {"time_s", world_time},
                              {"bodies", bodies},
                              {"contacts", cj},
                              {"script_errors", errs}});
  if (!r3.bodies.empty()) value["bodies3d"] = r3.bodies;
  return Result::success(std::move(value));
}

Result McpRuntime::predict(Context& ctx, int n) {
  if (n < 1 || n > 36000) return Result::failure("InvalidParams", "steps must be 1..36000");
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  // predict never starts the simulation (that would run the project's scripts):
  // a running one lends its gravity and live velocities, otherwise the scene as it is.
  before_call(ctx);

  Scene copy = *ctx.scene;
  std::string err;
  // Best: the backend copies itself, solver state and all; the live world is not touched.
  std::unique_ptr<IPhysics2D> physics = sim_ ? sim_->physics().clone() : nullptr;
  const bool exact_copy = physics != nullptr;
  if (!physics) {
    // The backend cannot copy itself (Box2D). A freshly built world lacks the solver state
    // of one that has been running (warm starting, sleep) and would drift from it, so
    // rebuild the live world the same way first: from here on both evolve identically.
    if (sim_ && !sim_->cold_restart(err)) return Result::failure("SimulationError", err);
    register_builtin_physics_backends();
    const std::string backend = sim_ ? std::string(sim_->physics().backend_name())
                                     : (ctx.project ? ctx.project->physics_backend : std::string());
    physics = make_physics(backend, err);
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
  }
  (void)exact_copy;

  const double dt = 1.0 / hz_of(ctx);
  const std::vector<EntityId> bodies = moving_bodies(copy);
  Prediction3 ahead3(sim_ ? sim_->physics3d() : nullptr, copy, ctx.project ? ctx.project->physics3d_backend : std::string());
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
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  int done = 0;
  bool out_of_time = false;
  for (int i = 1; i <= n; ++i) {
    if ((i & 15) == 0 && std::chrono::duration<double, std::milli>(clk::now() - t0).count() > call_budget_ms_) {
      out_of_time = true;
      for (auto& [id, pts] : path) {  // where everything was when the time ran out
        vec2 p{}, v{};
        float r = 0.0f;
        if (physics->body_state(id, p, r, v)) pts.push_back(v2(p));
      }
      ahead3.mark();
      break;
    }
    done = i;
    physics->step(dt);
    std::vector<Contact2> begun = physics->take_contacts();
    for (const Contact3& c : ahead3.step(dt)) begun.push_back(c);
    for (const Contact2& c : begun) {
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
      ahead3.mark();
    }
  }

  std::string text = "Prediction for " + std::to_string(done) + " steps (" + fmt("%.3f s", done * dt, 0) +
                     ") on a copy of the world; the scene is unchanged. Physics only (scripts do not run).\n";
  if (!sim_)
    text += "The playtest simulation is not running: predicted from the scene at rest (default gravity).\n";
  if (out_of_time)
    text += "STOPPED EARLY after " + std::to_string(done) + " of " + std::to_string(n) +
            " steps (time budget exceeded: the call may take " + fmt("%.1f s", call_budget_ms_ / 1000.0, 0) +
            " of real time). Ask for fewer steps.\n";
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
  const Report3 r3 = ahead3.result(copy, kMaxListed);
  text += r3.text;
  if (out.empty() && r3.bodies.empty()) text += "Nothing can move (no dynamic bodies).\n";
  for (const json& c : contacts)
    text += "  t=" + fmt("%.2f s", c["time_s"].get<double>(), 0) + ": '" + c["a_name"].get<std::string>() + "' " +
            (c["sensor"].get<bool>() ? "enters sensor of " : "touches ") + "'" + c["b_name"].get<std::string>() +
            "'\n";
  if (contacts.empty()) text += "No contacts begin.\n";
  json value{{"text", text},
             {"steps", done},
             {"requested_steps", n},
             {"stopped_early", out_of_time},
             {"simulation_running", sim_ != nullptr},
             {"bodies", out},
             {"contacts", contacts}};
  if (!r3.bodies.empty()) value["bodies3d"] = r3.bodies;
  return Result::success(std::move(value));
}

}  // namespace d3
