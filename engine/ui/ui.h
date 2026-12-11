// Kinex (D3 Engine) — screen-space UI: layout of UiRect elements (anchor + pivot + offset +
// size, vertical/horizontal stacks with spacing and padding), hit testing and the button
// logic (hover, press, click -> kinex.UiClick(id, name)). Pure data over the scene: the
// renderer side (quads, glyphs) is in ui_draw.h.
//
// Coordinates: pixels of the target (window drawable, screenshot), origin top-left, Y down.
// Draw order: UI roots in entity id order, each followed by its children (pre-order); later
// = on top. Hidden elements (visible = false) hide their whole subtree.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/ids.h"
#include "input/input.h"

namespace d3 {

class Scene;

struct UiNode {
  EntityId id = kNoEntity;
  float x = 0, y = 0, w = 0, h = 0;  // px
  int depth = 0;                     // 0 = a UI root
  bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

// Every visible UI element (entities with UiRect) in draw order.
void layout_ui(const Scene& scene, float width, float height, std::vector<UiNode>& out);
// Topmost element at the point (kNoEntity = none). buttons_only: enabled UiButtons only.
EntityId ui_hit(const Scene& scene, const std::vector<UiNode>& nodes, float x, float y, bool buttons_only);

// Button logic for one simulation step (after InputSystem::begin_step): sets UiButton
// hovered/pressed and emits UiClick(id, name) when a press that began on a button ends on
// it (mouse left or a finger). `capture` is the button being held (state between steps).
void update_ui(Scene& scene, const InputSystem& input, EntityId& capture, std::vector<ScriptInputEvent>& out);

}  // namespace d3
