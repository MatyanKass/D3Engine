#include "commands/builtin.h"

namespace d3 {

void register_builtin_commands(Registry& reg) {
  register_cells_commands(reg);
  register_journal_commands(reg);
  register_layer_commands(reg);
  register_physics_commands(reg);
  register_playtest_commands(reg);
  register_project_commands(reg);
  register_scene_commands(reg);
}

}  // namespace d3
