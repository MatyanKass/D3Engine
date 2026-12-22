// Cell world interface helpers and the factory slot. See cell_sim.h.
#include "cells/cell_sim.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace d3 {

namespace {

std::mutex& factory_mu() {
  static std::mutex mu;
  return mu;
}
CellSimFactory& factory() {
  static CellSimFactory f;
  return f;
}

}  // namespace

void CellRect::add(const CellRect& o) {
  if (o.empty()) return;
  if (empty()) {
    *this = o;
    return;
  }
  x0 = std::min(x0, o.x0);
  y0 = std::min(y0, o.y0);
  x1 = std::max(x1, o.x1);
  y1 = std::max(y1, o.y1);
}

void ICellSim::cell_at(vec2 w, int& x, int& y) const {
  const vec2 o = origin();
  const double cs = cell_size();
  const double fx = std::floor((double(w.x) - o.x) / cs), fy = std::floor((double(w.y) - o.y) / cs);
  // Far outside: clamp instead of overflowing int (the caller sees "outside").
  x = static_cast<int>(std::clamp(fx, -1.0e8, 1.0e8));
  y = static_cast<int>(std::clamp(fy, -1.0e8, 1.0e8));
}

void set_cell_sim_factory(CellSimFactory f) {
  std::lock_guard<std::mutex> lock(factory_mu());
  factory() = std::move(f);
}

std::unique_ptr<ICellSim> make_cell_sim(EntityId id, const CellWorld2D& c, vec2 origin, double dt, std::string& error) {
  CellSimFactory f;
  {
    std::lock_guard<std::mutex> lock(factory_mu());
    f = factory();
  }
  if (!f) {
    error = "CellWorld2D needs D3 Physics, and this build has none (configure with -DKINEX_WITH_D3PHYSICS=ON)";
    return nullptr;
  }
  return f(id, c, origin, dt, error);
}

int cell_optimization_from_name(const std::string& name) {
  for (int i = 0; i < 5; ++i)
    if (name == kCellOptimizationNames[i]) return i;
  return -1;
}

bool cell_world_needs_rebuild(const CellWorld2D& a, const CellWorld2D& b) {
  return a.width != b.width || a.height != b.height || a.cell_size != b.cell_size || a.materials != b.materials ||
         a.seed != b.seed || a.ambient_k != b.ambient_k;
}

bool operator==(const CellWorld2D& a, const CellWorld2D& b) {
  return !cell_world_needs_rebuild(a, b) && a.ticks_per_step == b.ticks_per_step && a.movement == b.movement &&
         a.levels == b.levels && a.pressure == b.pressure && a.heat == b.heat && a.electricity == b.electricity &&
         a.reactions == b.reactions && a.rules == b.rules && a.humidity == b.humidity && a.machines == b.machines &&
         a.heat_speed == b.heat_speed && a.couple_bodies == b.couple_bodies;
}

}  // namespace d3
