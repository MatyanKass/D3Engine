// UI layout, hit testing, buttons. See ui.h.
#include "ui/ui.h"

#include <algorithm>

#include "scene/scene.h"

namespace d3 {

namespace {

struct Rect {
  float x, y, w, h;
};

bool is_ui_root(const Scene& s, const Entity& e) {
  if (!e.ui_rect) return false;
  const Entity* p = e.parent != kNoEntity ? s.find(e.parent) : nullptr;
  return !p || !p->ui_rect;
}

void place(const Scene& s, const Entity& e, const Rect& r, int depth, std::vector<UiNode>& out) {
  out.push_back(UiNode{e.id, r.x, r.y, r.w, r.h, depth});
  if (depth >= 64) return;  // deeper UI trees are not drawn (and cannot recurse forever)
  const UiLayout* lay = e.ui_layout ? &*e.ui_layout : nullptr;
  Rect inner = r;
  if (lay) {
    inner.x += lay->padding.x;
    inner.y += lay->padding.y;
    inner.w = std::max(0.0f, r.w - lay->padding.x - lay->padding.z);
    inner.h = std::max(0.0f, r.h - lay->padding.y - lay->padding.w);
  }
  float cursor = lay ? (lay->direction == UiLayout::Vertical ? inner.y : inner.x) : 0.0f;
  for (EntityId cid : e.children) {
    const Entity* c = s.find(cid);
    if (!c || !c->ui_rect || !c->ui_rect->visible) continue;
    const UiRect& cr = *c->ui_rect;
    Rect rc{};
    if (lay) {
      if (lay->direction == UiLayout::Vertical) {
        rc.w = cr.size.x > 0 ? cr.size.x : inner.w;
        rc.h = cr.size.y > 0 ? cr.size.y : inner.h;
        rc.x = inner.x;
        rc.y = cursor;
        cursor += rc.h + lay->spacing;
      } else {
        rc.w = cr.size.x > 0 ? cr.size.x : inner.w;
        rc.h = cr.size.y > 0 ? cr.size.y : inner.h;
        rc.x = cursor;
        rc.y = inner.y;
        cursor += rc.w + lay->spacing;
      }
    } else {
      rc.w = cr.size.x > 0 ? cr.size.x : r.w;
      rc.h = cr.size.y > 0 ? cr.size.y : r.h;
      rc.x = r.x + cr.anchor.x * r.w + cr.offset.x - cr.pivot.x * rc.w;
      rc.y = r.y + cr.anchor.y * r.h + cr.offset.y - cr.pivot.y * rc.h;
    }
    place(s, *c, rc, depth + 1, out);
  }
}

}  // namespace

void layout_ui(const Scene& s, float width, float height, std::vector<UiNode>& out) {
  out.clear();
  const Rect screen{0, 0, width, height};
  for (const auto& [id, e] : s.entities()) {
    if (!is_ui_root(s, e) || !e.ui_rect->visible) continue;
    const UiRect& r = *e.ui_rect;
    Rect rc{};
    rc.w = r.size.x > 0 ? r.size.x : screen.w;
    rc.h = r.size.y > 0 ? r.size.y : screen.h;
    rc.x = r.anchor.x * screen.w + r.offset.x - r.pivot.x * rc.w;
    rc.y = r.anchor.y * screen.h + r.offset.y - r.pivot.y * rc.h;
    place(s, e, rc, 0, out);
  }
}

EntityId ui_hit(const Scene& s, const std::vector<UiNode>& nodes, float x, float y, bool buttons_only) {
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
    if (!it->contains(x, y)) continue;
    const Entity* e = s.find(it->id);
    if (!e) continue;
    if (buttons_only && (!e->ui_button || e->ui_button->disabled)) continue;
    return it->id;
  }
  return kNoEntity;
}

void update_ui(Scene& s, const InputSystem& in, EntityId& capture, std::vector<ScriptInputEvent>& out) {
  bool any_button = false;
  for (const auto& [id, e] : s.entities())
    if (e.ui_button) {
      any_button = true;
      break;
    }
  if (!any_button) {
    capture = kNoEntity;
    return;
  }
  std::vector<UiNode> nodes;
  layout_ui(s, float(in.viewport_width()), float(in.viewport_height()), nodes);
  const vec2 m = in.mouse();
  const EntityId hover = ui_hit(s, nodes, m.x, m.y, true);
  auto click_if_on = [&](EntityId over) {
    if (capture != kNoEntity && over == capture) {
      const Entity* e = s.find(capture);
      if (e && e->ui_button && !e->ui_button->disabled) out.push_back({"UiClick", nlohmann::json::array({capture, e->name})});
    }
    capture = kNoEntity;
  };
  // Mouse (left button).
  if (in.mouse_pressed(1)) capture = hover;
  if (in.mouse_released(1)) click_if_on(hover);
  // Touch: a finger that began on a button and lifts on it.
  for (const InputSystem::Touch& t : in.touches()) {
    const EntityId over = ui_hit(s, nodes, t.pos.x, t.pos.y, true);
    if (t.phase == InputEvent::Phase::Began) capture = over;
    else if (t.phase == InputEvent::Phase::Ended) click_if_on(over);
  }
  bool held = in.mouse_down(1);
  for (const InputSystem::Touch& t : in.touches()) held = held || t.phase != InputEvent::Phase::Ended;
  if (!held) capture = kNoEntity;
  // Hidden buttons keep no state; visible ones get this step's.
  std::vector<EntityId> buttons;
  for (const auto& [id, e] : s.entities())
    if (e.ui_button) buttons.push_back(id);
  for (EntityId id : buttons) {
    UiButton& b = *s.find(id)->ui_button;
    b.hovered = id == hover;
    b.pressed = id == capture && held;
  }
}

}  // namespace d3
