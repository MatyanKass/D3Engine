// ICellSim over D3 Physics: d3::phys::cells::CellWorld (+ CellBodies for the coupling
// with the rigid bodies of a "d3physics" backend). Built into d3physics2d when
// KINEX_WITH_D3PHYSICS is on; installed as the cell factory by
// register_builtin_physics_backends().
//
// It uses the C++ classes rather than the C interface (d3p_cells_*) of D3 Physics: the
// C interface has no seed and no coupling with the rigid world (CellBodies), both of
// which the engine needs. Every call here has its d3p_cells_* twin with the same
// meaning (paint, probe, stats, step, set_phases, materials, take_dirty, palette).
#include "cells/cell_sim_d3.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

#include "cells/cell_sim.h"
#include "core/log.h"
#include "d3/physics/cells/cell_bodies.h"
#include "d3/physics/cells/cell_world.h"
#include "d3/physics/cells/presets.h"
#include "d3/physics/d2/world.h"
#include "physics2d/physics_d3.h"

namespace d3 {

namespace {

namespace pc = ::d3::phys::cells;

const char* state_name(pc::State s) {
  switch (s) {
    case pc::State::Gas: return "gas";
    case pc::State::Liquid: return "liquid";
    case pc::State::Powder: return "powder";
    case pc::State::Solid: return "solid";
  }
  return "gas";
}

std::uint32_t phases_of(const CellWorld2D& c) {
  std::uint32_t f = 0;
  if (c.movement) f |= pc::CellWorld::Move;
  if (c.levels) f |= pc::CellWorld::Level;
  if (c.pressure) f |= pc::CellWorld::Pressure;
  if (c.heat) f |= pc::CellWorld::Heat;
  if (c.electricity) f |= pc::CellWorld::Electric;
  if (c.reactions) f |= pc::CellWorld::Matter;
  if (c.rules) f |= pc::CellWorld::Rules;
  if (c.humidity) f |= pc::CellWorld::Humidity;
  if (c.machines) f |= pc::CellWorld::Machines;
  return f;
}

class CellSimD3 final : public ICellSim {
 public:
  CellSimD3(EntityId id, const CellWorld2D& c, vec2 origin, double dt)
      : id_(id), settings_(c), origin_(origin), dt_(dt) {
    make_world(c);
  }

  // A fresh world for the settings `c` (size, cell size, seed, ambient, phases).
  void make_world(const CellWorld2D& c) {
    world_ptr_ = std::make_unique<pc::CellWorld>(c.width, c.height);
    W().params.cellSize = c.cell_size;
    W().params.dt = static_cast<float>(dt_);
    W().params.seed = static_cast<std::uint32_t>(c.seed);
    W().params.ambient = c.ambient_k;
    W().params.threads = threads_;
    W().setOptimization(optimization_);
    W().addStandardMaterials();  // the only set so far (CellWorld2D::Standard)
    for (int y = 0; y < c.height; ++y)
      for (int x = 0; x < c.width; ++x) W().setTemperature(x, y, c.ambient_k);
    settings_ = c;
    W().phases = phases_of(c);
    W().params.heatSpeed = c.heat_speed;
    // Palette: material color; air invisible so the scene behind shows, other gases see-through.
    palette_.clear();
    for (int m = 0; m < W().materialCount(); ++m) {
      const pc::CellMaterial& mat = W().material(m);
      std::uint32_t argb = mat.color;
      if (m == 0) argb = 0;
      else if (mat.state == pc::State::Gas && !mat.igniter) argb = (argb & 0x00FFFFFFu) | 0xA0000000u;
      palette_.push_back(argb);
    }
    rgba_.assign(std::size_t(c.width) * std::size_t(c.height) * 4, 0);
    redraw({0, 0, c.width - 1, c.height - 1});
    int x0, y0, x1, y1;
    W().takeDirty(x0, y0, x1, y1);  // what the constructor did is in the image already
    for (auto& [consumer, r] : consumers_) r = CellRect{0, 0, c.width - 1, c.height - 1};
  }

  EntityId entity() const override { return id_; }
  int width() const override { return W().width(); }
  int height() const override { return W().height(); }
  float cell_size() const override { return W().params.cellSize; }
  vec2 origin() const override { return origin_; }
  void set_origin(vec2 o) override {
    if (o.x == origin_.x && o.y == origin_.y) return;
    origin_ = o;
    // The terrain moves with the cells at the next update; the body world is not restarted.
    if (bodies_) bodies_->setOrigin(phys::d2::Vec2{o.x, o.y});
  }

  void apply_settings(const CellWorld2D& c) override {
    settings_ = c;
    W().phases = phases_of(c);
    W().params.heatSpeed = c.heat_speed;
    // Coupling off: Sim calls detach_bodies first (it knows the body world); if it did not,
    // at least the cells forget the bodies.
    if (!c.couple_bodies && bodies_) forget_bodies();
  }

  void detach_bodies(IPhysics2D* physics) override {
    if (!bodies_) return;
    std::uint64_t gen = 0;
    phys::d2::World* w = physics ? d3_world_of(physics, &gen) : nullptr;
    if (w && w == coupled_ && gen == generation_) bodies_->removeTerrain();  // takes the blocked cells back too
    forget_bodies();
  }

  void set_performance(int threads, int optimization) override {
    threads_ = std::max(threads, 0);
    optimization_ = std::clamp(optimization, 0, 4);
    W().params.threads = threads_;
    if (W().optimization() != optimization_) W().setOptimization(optimization_);
  }
  int optimization() const override { return W().optimization(); }

  int set_pressure(int x0, int y0, int x1, int y1, float atm) override {
    if (!clip(x0, y0, x1, y1)) return 0;
    int n = 0;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x)
        if (W().material(W().get(x, y)).state == pc::State::Gas) {
          W().setPressure(x, y, atm);
          ++n;
        }
    return n;
  }

  int set_humidity(int x0, int y0, int x1, int y1, float h) override {
    if (!clip(x0, y0, x1, y1)) return 0;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) W().setHumidity(x, y, h);
    return (x1 - x0 + 1) * (y1 - y0 + 1);
  }

  int paint_stroke(int material, int x0, int y0, int x1, int y1, int radius) override {
    if (material < 0 || material >= W().materialCount() || radius < 0) return 0;
    const int lim = 1 << 20;  // keep the stroke walk bounded for far-off points
    x0 = std::clamp(x0, -lim, lim), y0 = std::clamp(y0, -lim, lim);
    x1 = std::clamp(x1, -lim, lim), y1 = std::clamp(y1, -lim, lim);
    return W().paintStroke(x0, y0, x1, y1, radius, material);
  }

  bool set_direction(int x, int y, int dir) override {
    if (!W().inside(x, y)) return false;
    W().setDirection(x, y, dir & 3);
    return true;
  }
  bool set_slowness(int x, int y, int slow) override {
    if (!W().inside(x, y)) return false;
    W().setSlowness(x, y, std::clamp(slow, 0, 15));
    return true;
  }
  void set_control(int channel, float value) override { W().setControl(channel, value); }
  float control(int channel) const override { return W().control(channel); }
  double energy_made() const override { return W().energyMade(); }
  double power() const override { return W().power(); }

  std::vector<CellPresetInfo> presets() const override {
    std::vector<CellPresetInfo> out;
    for (const pc::Preset& p : pc::presets())
      out.push_back({p.id, p.nameRu, p.nameEn, p.aboutRu, p.aboutEn, p.width, p.height, p.cellSize, p.heatSpeed});
    return out;
  }

  bool build_preset(const std::string& id, IPhysics2D* physics, std::string& error) override {
    const pc::Preset* p = pc::findPreset(id);
    if (!p) {
      error = "no preset '" + id + "'";
      return false;
    }
    detach_bodies(physics);  // the terrain of the old cells
    CellWorld2D c = settings_;
    c.width = p->width;
    c.height = p->height;
    c.cell_size = p->cellSize;
    c.heat_speed = p->heatSpeed;
    make_world(c);
    if (!pc::buildPreset(id, W())) {
      error = "preset '" + id + "' could not be built";
      return false;
    }
    settings_.cell_size = W().params.cellSize;
    settings_.heat_speed = W().params.heatSpeed;
    W().phases = phases_of(settings_);  // the component's phases stay in charge
    redraw({0, 0, settings_.width - 1, settings_.height - 1});
    int x0, y0, x1, y1;
    W().takeDirty(x0, y0, x1, y1);
    for (auto& [consumer, r] : consumers_) r = CellRect{0, 0, settings_.width - 1, settings_.height - 1};
    return true;
  }
  const CellWorld2D& settings() const override { return settings_; }

  std::vector<CellMaterialInfo> materials() const override {
    std::vector<CellMaterialInfo> out;
    for (int m = 0; m < W().materialCount(); ++m)
      out.push_back({W().material(m).name, state_name(W().material(m).state), palette_[std::size_t(m)]});
    return out;
  }
  int find_material(const std::string& name) const override { return W().findMaterial(name); }

  int paint(int material, int x, int y, int radius) override {
    if (material < 0 || material >= W().materialCount()) return 0;
    if (x < -radius || y < -radius || x > W().width() + radius || y > W().height() + radius) return 0;
    return W().paint(x, y, radius, material);
  }

  int fill(int material, int x0, int y0, int x1, int y1) override {
    if (material < 0 || material >= W().materialCount()) return 0;
    if (!clip(x0, y0, x1, y1)) return 0;
    W().fill(x0, y0, x1, y1, material);
    return (x1 - x0 + 1) * (y1 - y0 + 1);
  }

  CellProbe probe(int x, int y) const override {
    CellProbe p;
    if (!W().inside(x, y)) return p;
    p.inside = true;
    p.material = W().get(x, y);
    p.name = W().material(p.material).name;
    p.temperature_k = W().temperature(x, y);
    p.pressure_atm = W().pressureAt(x, y);
    p.humidity = W().humidity(x, y);
    p.radiation = W().radiation(x, y);
    if (W().material(p.material).carrier > 0) p.direction = W().direction(x, y);
    const int carried = W().carried(x, y);
    if (carried >= 0 && carried < W().materialCount()) p.carried = W().material(carried).name;
    return p;
  }

  int set_temperature(int x0, int y0, int x1, int y1, float kelvin) override {
    if (!clip(x0, y0, x1, y1)) return 0;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) W().setTemperature(x, y, kelvin);
    return (x1 - x0 + 1) * (y1 - y0 + 1);
  }

  CellStats stats() const override {
    CellStats s;
    s.ticks = W().ticks();
    std::vector<int> counts(std::size_t(W().materialCount()), 0);
    const std::uint8_t* m = W().materials();
    const std::size_t n = std::size_t(W().width()) * std::size_t(W().height());
    for (std::size_t i = 0; i < n; ++i) ++counts[m[i]];
    for (int k = 0; k < W().materialCount(); ++k) {
      if (!counts[std::size_t(k)]) continue;
      s.by_material[W().material(k).name] = counts[std::size_t(k)];
      s.by_state[std::size_t(W().material(k).state)] += counts[std::size_t(k)];
    }
    s.mass_kg_per_m = W().mass();
    s.heat_j_per_m = W().heatEnergy();
    s.hash = W().stateHash();
    s.terrain_boxes = bodies_ ? bodies_->terrainBoxes() : 0;
    return s;
  }
  std::uint64_t hash() const override { return W().stateHash(); }

  void tick(int n) override {
    for (int i = 0; i < n; ++i) {
      W().tick();
      for (const auto& e : W().stateEvents()) {  // cleared by every tick: gather now
        if (events_.size() >= kMaxCellEventsPerStep) {
          ++dropped_;
          continue;
        }
        events_.push_back({e.x, e.y, W().material(e.from).name, W().material(e.to).name});
      }
    }
  }

  void set_focus(int x0, int y0, int x1, int y1) override { W().setFocus(x0, y0, x1, y1); }
  std::size_t take_events(std::vector<CellStateEvent>& out) override {
    out.insert(out.end(), events_.begin(), events_.end());
    events_.clear();
    return std::exchange(dropped_, std::size_t{0});
  }

  void step(IPhysics2D* physics) override {
    tick(settings_.ticks_per_step);
    if (!settings_.couple_bodies) return;
    std::uint64_t gen = 0;
    phys::d2::World* w = d3_world_of(physics, &gen);
    if (!w) {
      bodies_.reset();
      return;
    }
    if (!bodies_ || w != coupled_ || gen != generation_) {
      // A new body world (rebuilt from the scene) has no terrain of ours: only the cells
      // taken by the old bodies are given back. Non-const world: bodies push cells aside.
      if (bodies_) bodies_->removeBlocks();
      bodies_ = std::make_unique<pc::CellBodies>(*w, W(), phys::d2::Vec2{origin_.x, origin_.y});
      coupled_ = w;
      generation_ = gen;
    }
    bodies_->update();
  }

  const std::uint8_t* material_field() const override { return W().materials(); }

  const std::vector<std::uint8_t>& rgba() override {
    fold();
    return rgba_;
  }

  CellRect take_image_dirty(const void* consumer) override {
    fold();
    auto it = consumers_.find(consumer);
    if (it == consumers_.end()) {
      consumers_[consumer] = CellRect{};
      return CellRect{0, 0, W().width() - 1, W().height() - 1};
    }
    return std::exchange(it->second, CellRect{});
  }
  void forget_consumer(const void* consumer) override { consumers_.erase(consumer); }

 private:
  bool clip(int& x0, int& y0, int& x1, int& y1) const {
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, W().width() - 1);
    y1 = std::min(y1, W().height() - 1);
    return x0 <= x1 && y0 <= y1;
  }

  // Cell rectangle -> image (top row first) pixels.
  void redraw(const CellRect& r) {
    const int w = W().width(), h = W().height();
    const std::uint8_t* m = W().materials();
    for (int y = r.y0; y <= r.y1; ++y) {
      std::uint8_t* row = rgba_.data() + (std::size_t(h - 1 - y) * std::size_t(w) + std::size_t(r.x0)) * 4;
      const std::uint8_t* src = m + std::size_t(y) * std::size_t(w) + std::size_t(r.x0);
      for (int x = r.x0; x <= r.x1; ++x, row += 4, ++src) {
        const std::uint32_t c = palette_[*src];
        row[0] = std::uint8_t(c >> 16);
        row[1] = std::uint8_t(c >> 8);
        row[2] = std::uint8_t(c);
        row[3] = std::uint8_t(c >> 24);
      }
    }
  }

  // Takes the cell world's dirty rectangle: redraws it and hands it to every consumer.
  void fold() {
    int x0, y0, x1, y1;
    if (!W().takeDirty(x0, y0, x1, y1)) return;
    CellRect cells{x0, y0, x1, y1};
    if (!clip(cells.x0, cells.y0, cells.x1, cells.y1)) return;
    redraw(cells);
    const CellRect image{cells.x0, W().height() - 1 - cells.y1, cells.x1, W().height() - 1 - cells.y0};
    for (auto& [c, r] : consumers_) r.add(image);
  }

  pc::CellWorld& W() { return *world_ptr_; }
  const pc::CellWorld& W() const { return *world_ptr_; }

  void forget_bodies() {
    if (bodies_) bodies_->removeBlocks();
    bodies_.reset();
    coupled_ = nullptr;
    generation_ = 0;
  }

  EntityId id_;
  CellWorld2D settings_;
  vec2 origin_;
  double dt_;
  int threads_ = 0, optimization_ = 1;
  std::vector<CellStateEvent> events_;
  std::size_t dropped_ = 0;
  std::unique_ptr<pc::CellWorld> world_ptr_;  // never null after the constructor
  std::unique_ptr<pc::CellBodies> bodies_;
  phys::d2::World* coupled_ = nullptr;
  std::uint64_t generation_ = 0;
  std::vector<std::uint32_t> palette_;  // material -> 0xAARRGGBB as drawn
  std::vector<std::uint8_t> rgba_;
  std::map<const void*, CellRect> consumers_;
};

}  // namespace

void register_cell_sim_d3() {
  set_cell_sim_factory([](EntityId id, const CellWorld2D& c, vec2 origin, double dt,
                          std::string& error) -> std::unique_ptr<ICellSim> {
    // At most 2^20 cells (1024 x 1024 or 2048 x 512): about 50 MB and tens of ms per tick.
    if (c.width < 1 || c.height < 1 || c.width > 2048 || c.height > 2048 ||
        std::int64_t(c.width) * std::int64_t(c.height) > (std::int64_t(1) << 20) || !(c.cell_size > 0.0f) ||
        !std::isfinite(origin.x) || !std::isfinite(origin.y)) {
      error = "CellWorld2D: size must be 1..2048 cells a side and at most 1048576 cells, cell_size > 0 and the "
              "position finite";
      return nullptr;
    }
    return std::make_unique<CellSimD3>(id, c, origin, dt);
  });
}

}  // namespace d3
