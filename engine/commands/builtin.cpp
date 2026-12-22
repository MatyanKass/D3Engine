#include "commands/builtin.h"
#include "input/input_commands.h"
#include "splash/splash_commands.h"
#include "ui/ui_commands.h"

namespace d3 {

void register_builtin_commands(Registry& reg) {
  register_cells_commands(reg);
  register_input_commands(reg);  // engine/input
  register_audio_commands(reg);
  register_journal_commands(reg);
  register_layer_commands(reg);
  register_physics_commands(reg);
  register_physics3d_commands(reg);
  register_playtest_commands(reg);
  register_project_commands(reg);
  register_scene_commands(reg);
  register_splash_commands(reg);  // engine/splash
  register_ui_commands(reg);  // engine/ui
}

}  // namespace d3
