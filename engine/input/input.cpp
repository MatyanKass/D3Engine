// Input system. See input.h.
#include "input/input.h"

#include <algorithm>
#include <cmath>

#include "core/detmath.h"
#include "scene/scene.h"

namespace d3 {

using nlohmann::json;

namespace {

struct NamedCode {
  const char* name;
  int code;
};

// USB HID usage ids (= SDL scancodes).
const std::vector<NamedCode>& key_table() {
  static const std::vector<NamedCode> t = [] {
    std::vector<NamedCode> v;
    static const char* letters[] = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
                                    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"};
    for (int i = 0; i < 26; ++i) v.push_back({letters[i], 4 + i});
    static const char* digits[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    for (int i = 0; i < 10; ++i) v.push_back({digits[i], 30 + i});
    const NamedCode rest[] = {
        {"Enter", 40},       {"Escape", 41},     {"Backspace", 42},   {"Tab", 43},          {"Space", 44},
        {"Minus", 45},       {"Equals", 46},     {"LeftBracket", 47}, {"RightBracket", 48}, {"Backslash", 49},
        {"Semicolon", 51},   {"Apostrophe", 52}, {"Grave", 53},       {"Comma", 54},        {"Period", 55},
        {"Slash", 56},       {"CapsLock", 57},   {"F1", 58},          {"F2", 59},           {"F3", 60},
        {"F4", 61},          {"F5", 62},         {"F6", 63},          {"F7", 64},           {"F8", 65},
        {"F9", 66},          {"F10", 67},        {"F11", 68},         {"F12", 69},          {"PrintScreen", 70},
        {"ScrollLock", 71},  {"Pause", 72},      {"Insert", 73},      {"Home", 74},         {"PageUp", 75},
        {"Delete", 76},      {"End", 77},        {"PageDown", 78},    {"Right", 79},        {"Left", 80},
        {"Down", 81},        {"Up", 82},         {"NumLock", 83},     {"KpDivide", 84},     {"KpMultiply", 85},
        {"KpMinus", 86},     {"KpPlus", 87},     {"KpEnter", 88},     {"Kp1", 89},          {"Kp2", 90},
        {"Kp3", 91},         {"Kp4", 92},        {"Kp5", 93},         {"Kp6", 94},          {"Kp7", 95},
        {"Kp8", 96},         {"Kp9", 97},        {"Kp0", 98},         {"KpPeriod", 99},     {"LeftCtrl", 224},
        {"LeftShift", 225},  {"LeftAlt", 226},   {"LeftGui", 227},    {"RightCtrl", 228},   {"RightShift", 229},
        {"RightAlt", 230},   {"RightGui", 231}};
    for (const NamedCode& n : rest) v.push_back(n);
    return v;
  }();
  return t;
}

const NamedCode kMouse[] = {{"left", 1}, {"middle", 2}, {"right", 3}, {"x1", 4}, {"x2", 5}};
const NamedCode kPadButtons[] = {{"a", 0},          {"b", 1},           {"x", 2},          {"y", 3},
                                 {"back", 4},       {"guide", 5},       {"start", 6},      {"leftstick", 7},
                                 {"rightstick", 8}, {"leftshoulder", 9}, {"rightshoulder", 10}, {"dpup", 11},
                                 {"dpdown", 12},    {"dpleft", 13},     {"dpright", 14}};
const NamedCode kPadAxes[] = {{"leftx", 0},  {"lefty", 1},       {"rightx", 2},
                              {"righty", 3}, {"lefttrigger", 4}, {"righttrigger", 5}};

template <std::size_t N>
int find_code(const NamedCode (&t)[N], std::string_view name) {
  for (const NamedCode& n : t)
    if (name == n.name) return n.code;
  return -1;
}
template <std::size_t N>
const char* find_name(const NamedCode (&t)[N], int code) {
  for (const NamedCode& n : t)
    if (code == n.code) return n.name;
  return nullptr;
}

const char* phase_name(InputEvent::Phase p) {
  return p == InputEvent::Phase::Began ? "began" : p == InputEvent::Phase::Moved ? "moved" : "ended";
}

json num(float v) { return json(static_cast<double>(v)); }

}  // namespace

int key_code(std::string_view name) {
  for (const NamedCode& n : key_table())
    if (name == n.name) return n.code;
  return -1;
}
const char* key_name(int code) {
  for (const NamedCode& n : key_table())
    if (code == n.code) return n.name;
  return nullptr;
}
std::vector<std::string> key_names() {
  std::vector<std::string> v;
  for (const NamedCode& n : key_table()) v.push_back(n.name);
  return v;
}
int mouse_button_code(std::string_view name) { return find_code(kMouse, name); }
const char* mouse_button_name(int code) { return find_name(kMouse, code); }
int pad_button_code(std::string_view name) { return find_code(kPadButtons, name); }
const char* pad_button_name(int code) { return find_name(kPadButtons, code); }
int pad_axis_code(std::string_view name) { return find_code(kPadAxes, name); }
const char* pad_axis_name(int code) { return find_name(kPadAxes, code); }

// ---- JSON ----------------------------------------------------------------------

const json& input_event_schema() {
  static const json s = json::parse(R"J({
    "type": "object",
    "description": "one input event. type: key {key, down} | tap {key} (down, up next step) | mouse_move {x, y} | mouse_button {button, down, x?, y?} | click {x, y, button?} (move + down, up next step) | wheel {dx, dy} | touch {id, phase, x, y} | pad_button {pad?, button, down} | pad_axis {pad?, axis, value} | viewport {width, height}. at = step offset (0 = the next step). Pixels, origin top-left, Y down.",
    "properties": {
      "type": {"type": "string", "enum": ["key", "tap", "mouse_move", "mouse_button", "click", "wheel", "touch", "pad_button", "pad_axis", "viewport"]},
      "at": {"type": "integer", "minimum": 0, "maximum": 1000000},
      "key": {"type": "string", "maxLength": 32},
      "down": {"type": "boolean"},
      "x": {"type": "number", "minimum": -1e6, "maximum": 1e6},
      "y": {"type": "number", "minimum": -1e6, "maximum": 1e6},
      "button": {"type": "string", "maxLength": 32},
      "dx": {"type": "number", "minimum": -1e6, "maximum": 1e6},
      "dy": {"type": "number", "minimum": -1e6, "maximum": 1e6},
      "id": {"type": "integer", "minimum": 0, "maximum": 1000000},
      "phase": {"type": "string", "enum": ["began", "moved", "ended"]},
      "pad": {"type": "integer", "minimum": 0, "maximum": 3},
      "axis": {"type": "string", "maxLength": 32},
      "value": {"type": "number", "minimum": -1, "maximum": 1},
      "width": {"type": "integer", "minimum": 1, "maximum": 16384},
      "height": {"type": "integer", "minimum": 1, "maximum": 16384},
      "step": {"type": "integer", "minimum": 0}
    },
    "required": ["type"],
    "additionalProperties": false
  })J");
  return s;
}

bool input_events_from_json(const json& j, std::vector<TimedInputEvent>& out, std::string& error) {
  if (!j.is_object() || !j.contains("type") || !j["type"].is_string()) {
    error = "event needs a string 'type'";
    return false;
  }
  const std::string type = j["type"].get<std::string>();
  const std::uint64_t at = j.value("at", std::uint64_t{0});
  const float x = j.value("x", 0.0f), y = j.value("y", 0.0f);
  auto need = [&](const char* field) {
    if (j.contains(field)) return true;
    error = type + " event needs '" + field + "'";
    return false;
  };
  InputEvent e;
  if (type == "key" || type == "tap") {
    if (!need("key")) return false;
    const std::string k = j["key"].get<std::string>();
    e.type = InputEvent::Type::Key;
    e.code = key_code(k);
    if (e.code < 0) {
      error = "unknown key '" + k + "' (see input.keys)";
      return false;
    }
    if (type == "tap") {
      e.down = true;
      out.push_back({at, e});
      e.down = false;
      out.push_back({at + 1, e});
      return true;
    }
    if (!need("down")) return false;
    e.down = j["down"].get<bool>();
  } else if (type == "mouse_move") {
    if (!need("x") || !need("y")) return false;
    e.type = InputEvent::Type::MouseMove;
    e.x = x;
    e.y = y;
  } else if (type == "mouse_button" || type == "click") {
    const std::string b = j.value("button", std::string("left"));
    const int code = mouse_button_code(b);
    if (code < 0) {
      error = "unknown mouse button '" + b + "' (left, right, middle, x1, x2)";
      return false;
    }
    if (type == "click" && (!need("x") || !need("y"))) return false;
    if (j.contains("x") && j.contains("y")) {
      InputEvent m;
      m.type = InputEvent::Type::MouseMove;
      m.x = x;
      m.y = y;
      out.push_back({at, m});
    }
    e.type = InputEvent::Type::MouseButton;
    e.code = code;
    if (type == "click") {
      e.down = true;
      out.push_back({at, e});
      e.down = false;
      out.push_back({at + 1, e});
      return true;
    }
    if (!need("down")) return false;
    e.down = j["down"].get<bool>();
  } else if (type == "wheel") {
    e.type = InputEvent::Type::Wheel;
    e.x = j.value("dx", 0.0f);
    e.y = j.value("dy", 0.0f);
  } else if (type == "touch") {
    if (!need("id") || !need("phase") || !need("x") || !need("y")) return false;
    e.type = InputEvent::Type::Touch;
    e.code = j["id"].get<int>();
    const std::string p = j["phase"].get<std::string>();
    e.phase = p == "began" ? InputEvent::Phase::Began : p == "moved" ? InputEvent::Phase::Moved : InputEvent::Phase::Ended;
    e.x = x;
    e.y = y;
  } else if (type == "pad_button") {
    if (!need("button") || !need("down")) return false;
    e.type = InputEvent::Type::PadButton;
    e.pad = j.value("pad", 0);
    e.code = pad_button_code(j["button"].get<std::string>());
    if (e.code < 0) {
      error = "unknown gamepad button '" + j["button"].get<std::string>() + "'";
      return false;
    }
    e.down = j["down"].get<bool>();
  } else if (type == "pad_axis") {
    if (!need("axis") || !need("value")) return false;
    e.type = InputEvent::Type::PadAxis;
    e.pad = j.value("pad", 0);
    e.code = pad_axis_code(j["axis"].get<std::string>());
    if (e.code < 0) {
      error = "unknown gamepad axis '" + j["axis"].get<std::string>() + "'";
      return false;
    }
    e.x = j["value"].get<float>();
  } else if (type == "viewport") {
    if (!need("width") || !need("height")) return false;
    e.type = InputEvent::Type::Viewport;
    e.x = j["width"].get<float>();
    e.y = j["height"].get<float>();
  } else {
    error = "unknown event type '" + type + "'";
    return false;
  }
  if (e.pad < 0 || e.pad >= InputSystem::kPads) {
    error = "pad must be 0..3";
    return false;
  }
  out.push_back({at, e});
  return true;
}

json input_event_to_json(const InputEvent& e) {
  switch (e.type) {
    case InputEvent::Type::Key: return json{{"type", "key"}, {"key", key_name(e.code) ? key_name(e.code) : "?"}, {"down", e.down}};
    case InputEvent::Type::MouseMove: return json{{"type", "mouse_move"}, {"x", num(e.x)}, {"y", num(e.y)}};
    case InputEvent::Type::MouseButton:
      return json{{"type", "mouse_button"}, {"button", mouse_button_name(e.code) ? mouse_button_name(e.code) : "left"},
                  {"down", e.down}};
    case InputEvent::Type::Wheel: return json{{"type", "wheel"}, {"dx", num(e.x)}, {"dy", num(e.y)}};
    case InputEvent::Type::Touch:
      return json{{"type", "touch"}, {"id", e.code}, {"phase", phase_name(e.phase)}, {"x", num(e.x)}, {"y", num(e.y)}};
    case InputEvent::Type::PadButton:
      return json{{"type", "pad_button"}, {"pad", e.pad}, {"button", pad_button_name(e.code) ? pad_button_name(e.code) : "a"},
                  {"down", e.down}};
    case InputEvent::Type::PadAxis:
      return json{{"type", "pad_axis"}, {"pad", e.pad}, {"axis", pad_axis_name(e.code) ? pad_axis_name(e.code) : "leftx"},
                  {"value", num(e.x)}};
    case InputEvent::Type::Viewport:
      return json{{"type", "viewport"}, {"width", int(e.x)}, {"height", int(e.y)}};
  }
  return json::object();
}

// ---- camera ----------------------------------------------------------------------

ScreenView screen_view_of(const Scene& scene) {
  ScreenView v;
  for (const auto& [id, e] : scene.entities()) {
    if (!e.camera) continue;
    const Transform2D w = scene.world_transform(id);
    v.center = w.pos;
    v.rot = w.rot;
    const float zoom = e.camera->zoom > 1e-4f ? e.camera->zoom : 1.0f;
    v.view_height = e.camera->view_height / zoom;
    break;
  }
  return v;
}

vec2 screen_to_world(const ScreenView& v, vec2 px, int width, int height) {
  const float W = float(std::max(width, 1)), H = float(std::max(height, 1));
  const float vh = v.view_height > 1e-6f ? v.view_height : 10.0f;
  const float vw = vh * W / H;
  const float lx = (px.x / W - 0.5f) * vw;
  const float ly = (0.5f - px.y / H) * vh;
  const float c = float(detmath::cos(v.rot)), s = float(detmath::sin(v.rot));
  return {v.center.x + c * lx - s * ly, v.center.y + s * lx + c * ly};
}

vec2 world_to_screen(const ScreenView& v, vec2 w, int width, int height) {
  const float W = float(std::max(width, 1)), H = float(std::max(height, 1));
  const float vh = v.view_height > 1e-6f ? v.view_height : 10.0f;
  const float vw = vh * W / H;
  const float rx = w.x - v.center.x, ry = w.y - v.center.y;
  const float c = float(detmath::cos(v.rot)), s = float(detmath::sin(v.rot));
  const float lx = c * rx + s * ry, ly = -s * rx + c * ry;
  return {(lx / vw + 0.5f) * W, (0.5f - ly / vh) * H};
}

// ---- InputSystem -----------------------------------------------------------------

bool InputSystem::schedule(const InputEvent& e, std::uint64_t step) {
  if (pending_.size() >= kMaxPending) return false;
  pending_.emplace(std::max(step, current_step_ + 1), e);
  return true;
}

bool InputSystem::key_down(int c) const { return c >= 0 && c < kKeys && keys_[size_t(c)]; }
bool InputSystem::key_pressed(int c) const { return c >= 0 && c < kKeys && key_went_down_[size_t(c)]; }
bool InputSystem::key_released(int c) const { return c >= 0 && c < kKeys && key_went_up_[size_t(c)]; }
bool InputSystem::mouse_down(int b) const { return b >= 1 && b <= 5 && mouse_btn_[size_t(b)]; }
bool InputSystem::mouse_pressed(int b) const { return b >= 1 && b <= 5 && mouse_went_down_[size_t(b)]; }
bool InputSystem::mouse_released(int b) const { return b >= 1 && b <= 5 && mouse_went_up_[size_t(b)]; }
bool InputSystem::pad_down(int p, int b) const {
  return p >= 0 && p < kPads && b >= 0 && b < kPadButtons && pad_btn_[size_t(p)][size_t(b)];
}
bool InputSystem::pad_pressed(int p, int b) const {
  return p >= 0 && p < kPads && b >= 0 && b < kPadButtons && pad_went_down_[size_t(p)][size_t(b)];
}
float InputSystem::pad_axis(int p, int a) const {
  return p >= 0 && p < kPads && a >= 0 && a < kPadAxes ? pad_axis_[size_t(p)][size_t(a)] : 0.0f;
}

void InputSystem::apply(const InputEvent& e, std::vector<ScriptInputEvent>* out) {
  auto emit = [&](const char* name, json args) {
    if (out) out->push_back({name, std::move(args)});
  };
  switch (e.type) {
    case InputEvent::Type::Key: {
      if (e.code < 0 || e.code >= kKeys) return;
      const auto k = size_t(e.code);
      if (keys_[k] == e.down) return;  // key repeat / duplicate
      keys_[k] = e.down;
      (e.down ? key_went_down_ : key_went_up_)[k] = true;
      emit(e.down ? "KeyDown" : "KeyUp", json::array({key_name(e.code) ? key_name(e.code) : "?"}));
      break;
    }
    case InputEvent::Type::MouseMove: mouse_ = {e.x, e.y}; break;
    case InputEvent::Type::MouseButton: {
      if (e.code < 1 || e.code > 5) return;
      const auto b = size_t(e.code);
      if (mouse_btn_[b] == e.down) return;
      mouse_btn_[b] = e.down;
      (e.down ? mouse_went_down_ : mouse_went_up_)[b] = true;
      emit(e.down ? "MouseDown" : "MouseUp", json::array({mouse_button_name(e.code), num(mouse_.x), num(mouse_.y)}));
      break;
    }
    case InputEvent::Type::Wheel:
      wheel_.x += e.x;
      wheel_.y += e.y;
      break;
    case InputEvent::Type::Touch: {
      auto it = std::find_if(touches_.begin(), touches_.end(), [&](const Touch& t) { return t.id == e.code; });
      if (it == touches_.end()) {
        if (touches_.size() >= 16) return;  // more fingers than any screen reports
        it = touches_.insert(std::upper_bound(touches_.begin(), touches_.end(), e.code,
                                              [](int id, const Touch& t) { return id < t.id; }),
                             Touch{e.code, {}, InputEvent::Phase::Began});
      }
      it->pos = {e.x, e.y};
      it->phase = e.phase;
      emit("Touch", json::array({e.code, phase_name(e.phase), num(e.x), num(e.y)}));
      break;
    }
    case InputEvent::Type::PadButton:
      if (e.pad < 0 || e.pad >= kPads || e.code < 0 || e.code >= kPadButtons) return;
      if (pad_btn_[size_t(e.pad)][size_t(e.code)] == e.down) return;
      pad_btn_[size_t(e.pad)][size_t(e.code)] = e.down;
      if (e.down) pad_went_down_[size_t(e.pad)][size_t(e.code)] = true;
      break;
    case InputEvent::Type::PadAxis:
      if (e.pad < 0 || e.pad >= kPads || e.code < 0 || e.code >= kPadAxes) return;
      pad_axis_[size_t(e.pad)][size_t(e.code)] = std::clamp(e.x, -1.0f, 1.0f);
      break;
    case InputEvent::Type::Viewport:
      vp_w_ = std::clamp(int(e.x), 1, 16384);
      vp_h_ = std::clamp(int(e.y), 1, 16384);
      break;
  }
}

void InputSystem::begin_step(std::uint64_t step, std::vector<ScriptInputEvent>* out) {
  // Values of the actions as the previous step ended (for edges).
  action_prev_.clear();
  for (const auto& [name, src] : bindings_) action_prev_[name] = action_value(name);
  keys_prev_ = keys_;
  mouse_prev_ = mouse_btn_;
  pad_prev_ = pad_btn_;
  pad_axis_prev_ = pad_axis_;
  key_went_down_.reset();
  key_went_up_.reset();
  mouse_went_down_ = {};
  mouse_went_up_ = {};
  for (auto& p : pad_went_down_) p.reset();
  wheel_ = {};
  // Ended touches lived for one step.
  std::erase_if(touches_, [](const Touch& t) { return t.phase == InputEvent::Phase::Ended; });
  for (Touch& t : touches_) t.phase = InputEvent::Phase::Moved;

  current_step_ = step;
  const vec2 mouse_before = mouse_;
  auto end = pending_.upper_bound(step);
  for (auto it = pending_.begin(); it != end; ++it) {
    if (recording_) recorded_.push_back({step, it->second});
    apply(it->second, out);
  }
  pending_.erase(pending_.begin(), end);

  if (out) {
    if (!(mouse_ == mouse_before)) out->push_back({"MouseMove", json::array({num(mouse_.x), num(mouse_.y)})});
    if (wheel_.x != 0.0f || wheel_.y != 0.0f) out->push_back({"Wheel", json::array({num(wheel_.x), num(wheel_.y)})});
    for (const auto& [name, src] : bindings_) {
      if (action_pressed(name)) out->push_back({"Action", json::array({name, true, num(action_value(name))})});
      else if (action_released(name)) out->push_back({"Action", json::array({name, false, num(action_value(name))})});
    }
  }
}

// ---- actions -----------------------------------------------------------------------

namespace {

struct Source {
  enum Kind { Key, Mouse, PadButton, PadAxisPos, PadAxisNeg, TouchAny } kind = Key;
  int code = 0;
};

bool parse_source(const std::string& s, Source& out, std::string& error) {
  const auto colon = s.find(':');
  const std::string dev = colon == std::string::npos ? "" : s.substr(0, colon);
  std::string name = colon == std::string::npos ? s : s.substr(colon + 1);
  if (dev == "key") {
    out = {Source::Key, key_code(name)};
  } else if (dev == "mouse") {
    out = {Source::Mouse, mouse_button_code(name)};
  } else if (dev == "gamepad") {
    if (!name.empty() && (name.back() == '+' || name.back() == '-')) {
      const bool pos = name.back() == '+';
      name.pop_back();
      out = {pos ? Source::PadAxisPos : Source::PadAxisNeg, pad_axis_code(name)};
    } else {
      out = {Source::PadButton, pad_button_code(name)};
    }
  } else if (dev == "touch" && name == "any") {
    out = {Source::TouchAny, 0};
  } else {
    error = "source '" + s + "': use key:<Key>, mouse:<button>, gamepad:<button>, gamepad:<axis>+|-, touch:any";
    return false;
  }
  if (out.code < 0) {
    error = "source '" + s + "': unknown name '" + name + "'";
    return false;
  }
  return true;
}

}  // namespace

bool InputSystem::bind(const std::string& action, const std::vector<std::string>& sources, std::string& error) {
  if (action.empty() || action.size() > 64) {
    error = "action name must be 1..64 characters";
    return false;
  }
  if (sources.size() > 16) {
    error = "at most 16 sources per action";
    return false;
  }
  for (const std::string& s : sources) {
    Source src;
    if (!parse_source(s, src, error)) return false;
  }
  if (sources.empty()) {
    bindings_.erase(action);
    return true;
  }
  if (!bindings_.count(action) && bindings_.size() >= 256) {
    error = "at most 256 actions";
    return false;
  }
  bindings_[action] = sources;
  return true;
}

float InputSystem::source_value(const std::string& s, bool prev) const {
  Source src;
  std::string err;
  if (!parse_source(s, src, err)) return 0.0f;
  switch (src.kind) {
    case Source::Key: return (prev ? keys_prev_ : keys_)[size_t(src.code)] ? 1.0f : 0.0f;
    case Source::Mouse: return (prev ? mouse_prev_ : mouse_btn_)[size_t(src.code)] ? 1.0f : 0.0f;
    case Source::PadButton: {
      float v = 0.0f;
      for (int p = 0; p < kPads; ++p) v = std::max(v, (prev ? pad_prev_ : pad_btn_)[size_t(p)][size_t(src.code)] ? 1.0f : 0.0f);
      return v;
    }
    case Source::PadAxisPos:
    case Source::PadAxisNeg: {
      float v = 0.0f;
      for (int p = 0; p < kPads; ++p) {
        const float a = (prev ? pad_axis_prev_ : pad_axis_)[size_t(p)][size_t(src.code)];
        v = std::max(v, src.kind == Source::PadAxisPos ? std::max(a, 0.0f) : std::max(-a, 0.0f));
      }
      return v;
    }
    case Source::TouchAny:
      if (prev) return 0.0f;  // edges come from the Began/Ended phases below
      for (const Touch& t : touches_)
        if (t.phase != InputEvent::Phase::Ended) return 1.0f;
      return 0.0f;
  }
  return 0.0f;
}

float InputSystem::action_value(const std::string& action) const {
  auto it = bindings_.find(action);
  if (it == bindings_.end()) return 0.0f;
  float v = 0.0f;
  for (const std::string& s : it->second) v = std::max(v, source_value(s, false));
  return v;
}

bool InputSystem::action_pressed(const std::string& action) const {
  auto it = bindings_.find(action);
  if (it == bindings_.end()) return false;
  const auto prev = action_prev_.find(action);
  const float before = prev == action_prev_.end() ? 0.0f : prev->second;
  if (before < 0.5f && action_value(action) >= 0.5f) return true;
  // A tap inside one step: went down and up again.
  for (const std::string& s : it->second) {
    Source src;
    std::string err;
    if (!parse_source(s, src, err)) continue;
    if (src.kind == Source::Key && key_went_down_[size_t(src.code)]) return true;
    if (src.kind == Source::Mouse && mouse_went_down_[size_t(src.code)]) return true;
    if (src.kind == Source::TouchAny)
      for (const Touch& t : touches_)
        if (t.phase == InputEvent::Phase::Began) return true;
    if (src.kind == Source::PadButton)
      for (int p = 0; p < kPads; ++p)
        if (pad_went_down_[size_t(p)][size_t(src.code)]) return true;
  }
  return false;
}

bool InputSystem::action_released(const std::string& action) const {
  auto it = bindings_.find(action);
  if (it == bindings_.end()) return false;
  const auto prev = action_prev_.find(action);
  const float before = prev == action_prev_.end() ? 0.0f : prev->second;
  if (before >= 0.5f && action_value(action) < 0.5f) return true;
  for (const std::string& s : it->second) {
    Source src;
    std::string err;
    if (!parse_source(s, src, err)) continue;
    if (src.kind == Source::Key && key_went_up_[size_t(src.code)]) return true;
    if (src.kind == Source::Mouse && mouse_went_up_[size_t(src.code)]) return true;
    if (src.kind == Source::TouchAny)
      for (const Touch& t : touches_)
        if (t.phase == InputEvent::Phase::Ended) return true;
  }
  return false;
}

bool InputSystem::load_bindings_json(const json& j, std::string& error) {
  if (!j.is_object() || !j.contains("actions") || !j["actions"].is_object()) {
    error = "expected {\"actions\": {\"name\": [\"key:Space\", ...]}}";
    return false;
  }
  for (const auto& [name, srcs] : j["actions"].items()) {
    if (!srcs.is_array()) {
      error = "actions." + name + ": expected an array of sources";
      return false;
    }
    std::vector<std::string> v;
    for (const auto& s : srcs) {
      if (!s.is_string()) {
        error = "actions." + name + ": sources are strings";
        return false;
      }
      v.push_back(s.get<std::string>());
    }
    if (!bind(name, v, error)) {
      error = "actions." + name + ": " + error;
      return false;
    }
  }
  return true;
}

// ---- recording -----------------------------------------------------------------------

void InputSystem::start_recording() {
  recorded_.clear();
  recording_ = true;
}

json InputSystem::recording_json() const {
  json arr = json::array();
  for (const auto& [step, e] : recorded_) {
    json j = input_event_to_json(e);
    j["step"] = step;
    arr.push_back(std::move(j));
  }
  return arr;
}

}  // namespace d3
