// Kinex (D3 Engine) — ui.* commands (registered with the built-ins).
#pragma once

namespace d3 {

class Registry;

// ui.add, ui.layout, ui.hit, ui.click, ui.measure_text
void register_ui_commands(Registry& reg);

}  // namespace d3
