// Kinex (D3 Engine) — input: keyboard, mouse, touch, gamepad and named actions.
//
// Everything that reaches the game is an InputEvent. The platform (SDL window),
// injection (input.inject, MCP playtest_step `input`, tests) and replays all feed
// the same queue; events are scheduled for a fixed simulation step and applied at
// the start of that step (InputSystem::begin_step), so a recorded event list
// replays bit for bit: same events at the same steps -> same world.
//
// Per step the system knows what is down now and what went down / up during the
// step (pressed/released edges; a tap inside one step is pressed AND released).
// Mouse and touch positions are screen pixels, origin top-left, Y down; the world
// position of the mouse comes from the scene's first Camera2D and the viewport
// (viewport events, default 1280x720).
//
// Actions: input.bind("jump", {"key:Space", "gamepad:a"}); value = max over its
// sources (0..1), down when value >= 0.5. Source names:
//   key:<Key>            Space, A..Z, 0..9, Left, Right, Up, Down, Enter, Escape, LeftShift, F1..F12 (key_names())
//   mouse:left|right|middle|x1|x2
//   gamepad:<button>     a b x y back guide start leftstick rightstick leftshoulder rightshoulder dpup dpdown dpleft dpright
//   gamepad:<axis>+ / -  leftx lefty rightx righty lefttrigger righttrigger (half axis, 0..1)
//   touch:any            any finger down
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/vec.h"

namespace d3 {

class Scene;

struct InputEvent {
  enum class Type : std::uint8_t { Key, MouseMove, MouseButton, Wheel, Touch, PadButton, PadAxis, Viewport };
  enum class Phase : std::uint8_t { Began, Moved, Ended };
  Type type = Type::Key;
  int code = 0;  // Key: scancode (USB HID usage, = SDL scancode); MouseButton: 1..5; Touch: finger id;
                 // PadButton/PadAxis: button/axis index
  int pad = 0;   // gamepad slot 0..3
  bool down = false;
  Phase phase = Phase::Began;
  float x = 0, y = 0;  // pixels (mouse/touch), wheel dx/dy, axis value in x, viewport width/height
};

// What scripts receive (kinex.<name>:Connect(fn(args...))).
struct ScriptInputEvent {
  std::string name;     // KeyDown KeyUp MouseDown MouseUp MouseMove Wheel Touch Action
  nlohmann::json args;  // array of handler arguments
};

// Name tables (stable strings used in JSON, commands and bindings).
int key_code(std::string_view name);  // -1 if unknown
const char* key_name(int code);      // nullptr if unknown
std::vector<std::string> key_names();
int mouse_button_code(std::string_view name);  // 1..5, -1 if unknown
const char* mouse_button_name(int code);
int pad_button_code(std::string_view name);
const char* pad_button_name(int code);
int pad_axis_code(std::string_view name);
const char* pad_axis_name(int code);

// JSON <-> event. One JSON item may expand to several events at consecutive steps
// ("click" = move + down at `at`, up at `at`+1; "tap" = key down at `at`, up at `at`+1).
struct TimedInputEvent {
  std::uint64_t at = 0;  // step offset (inject) or absolute step (recording)
  InputEvent event;
};
bool input_events_from_json(const nlohmann::json& item, std::vector<TimedInputEvent>& out, std::string& error);
nlohmann::json input_event_to_json(const InputEvent& e);
// JSON schema of one event item (shared by input.inject, playtest.step and the MCP tool).
const nlohmann::json& input_event_schema();

// 2D view of a scene for screen <-> world (the first Camera2D, as the renderer uses it).
struct ScreenView {
  vec2 center{};
  float rot = 0.0f;
  float view_height = 10.0f;
};
ScreenView screen_view_of(const Scene& scene);
vec2 screen_to_world(const ScreenView& v, vec2 px, int width, int height);
vec2 world_to_screen(const ScreenView& v, vec2 world, int width, int height);

class InputSystem {
 public:
  static constexpr int kKeys = 512;
  static constexpr int kPads = 4;
  static constexpr int kPadButtons = 16;
  static constexpr int kPadAxes = 6;
  static constexpr std::size_t kMaxPending = 100000;

  struct Touch {
    int id = 0;
    vec2 pos{};
    InputEvent::Phase phase = InputEvent::Phase::Began;
  };

  // Schedules an event for absolute step `step` (applied at begin_step(step)). Events
  // for a step that already began go to the next step. False when the queue is full.
  bool schedule(const InputEvent& e, std::uint64_t step);
  // Live platform events: applied at the next step.
  bool push_live(const InputEvent& e) { return schedule(e, current_step_ + 1); }
  std::uint64_t current_step() const { return current_step_; }
  std::size_t pending() const { return pending_.size(); }
  void clear_pending() { pending_.clear(); }

  // Start of simulation step `step`: applies the events scheduled up to it (in
  // order), computes edges and the script events of this step (deterministic order).
  void begin_step(std::uint64_t step, std::vector<ScriptInputEvent>* script_events = nullptr);

  // ---- state of the current step ----
  bool key_down(int code) const;
  bool key_pressed(int code) const;
  bool key_released(int code) const;
  vec2 mouse() const { return mouse_; }
  bool mouse_down(int button) const;
  bool mouse_pressed(int button) const;
  bool mouse_released(int button) const;
  vec2 wheel() const { return wheel_; }  // this step
  const std::vector<Touch>& touches() const { return touches_; }  // id order; ended touches stay for their step
  bool pad_down(int pad, int button) const;
  bool pad_pressed(int pad, int button) const;
  float pad_axis(int pad, int axis) const;
  int viewport_width() const { return vp_w_; }
  int viewport_height() const { return vp_h_; }

  // ---- actions ----
  // Replaces the sources of an action (empty = remove). error names a bad source.
  bool bind(const std::string& action, const std::vector<std::string>& sources, std::string& error);
  bool unbind(const std::string& action) { return bindings_.erase(action) > 0; }
  const std::map<std::string, std::vector<std::string>>& bindings() const { return bindings_; }
  float action_value(const std::string& action) const;
  bool action_down(const std::string& action) const { return action_value(action) >= 0.5f; }
  bool action_pressed(const std::string& action) const;
  bool action_released(const std::string& action) const;
  // Loads {"actions": {"name": ["key:Space", ...]}} (the project's input.json).
  bool load_bindings_json(const nlohmann::json& j, std::string& error);

  // ---- recording ----
  // While recording, every applied event is kept with the step it was applied at.
  void start_recording();
  void stop_recording() { recording_ = false; }
  bool recording() const { return recording_; }
  // [{"step": N, ...event}] — feed it back with schedule() at the same steps to replay.
  nlohmann::json recording_json() const;

 private:
  float source_value(const std::string& source, bool previous) const;
  void apply(const InputEvent& e, std::vector<ScriptInputEvent>* out);

  std::multimap<std::uint64_t, InputEvent> pending_;  // equal steps keep insertion order
  std::uint64_t current_step_ = 0;

  std::bitset<kKeys> keys_, keys_prev_, key_went_down_, key_went_up_;
  vec2 mouse_{};
  std::array<bool, 6> mouse_btn_{}, mouse_prev_{}, mouse_went_down_{}, mouse_went_up_{};
  vec2 wheel_{};
  std::vector<Touch> touches_;
  std::array<std::bitset<kPadButtons>, kPads> pad_btn_{}, pad_prev_{}, pad_went_down_{};
  std::array<std::array<float, kPadAxes>, kPads> pad_axis_{}, pad_axis_prev_{};
  int vp_w_ = 1280, vp_h_ = 720;

  std::map<std::string, std::vector<std::string>> bindings_;
  std::map<std::string, float> action_prev_;  // values at the end of the previous step

  bool recording_ = false;
  std::vector<std::pair<std::uint64_t, InputEvent>> recorded_;
};

}  // namespace d3
