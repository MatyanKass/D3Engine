#include "commands/builtin.h"

namespace d3 {

void register_builtin_commands(Registry& reg) {
  register_journal_commands(reg);
}

}  // namespace d3
