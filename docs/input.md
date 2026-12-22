---
name: input
description: Player input in Kinex — keyboard, mouse (screen and world position), multi-touch, gamepads, named actions, script events, and deterministic input injection/recording for tests, MCP playtests and replays.
---

# Input

Everything a player does reaches the game as an **input event**: a key, a mouse move or button, the wheel, a
finger, a gamepad button or axis, a viewport size. The window (`kinex run`), injection (`input.inject`, the MCP
`playtest_step` tool's `input` list, tests) and replays all feed **one queue**. Each event is scheduled for a
fixed simulation step and applied at the start of that step, before physics and scripts. Same events at the
same steps = the same game, bit for bit.

Code: `engine/input` (`InputSystem`, `input.*` commands), `engine/platform/window_sdl.cpp` (SDL3 -> events).

## Coordinates

- Mouse and touch: **pixels of the target, origin top-left, Y down** (the window's drawable pixels; HiDPI is
  handled). The viewport defaults to 1280x720 until the window reports its size (a `viewport` event).
- `input.mouse` also gives `world`: the point under the cursor in meters through the scene's first `Camera2D`
  (its position, rotation, `view_height / zoom`).

## State in a step

| Command | Returns |
| --- | --- |
| `input.key {key}` | `down` (held now), `pressed` / `released` (went down / up during this step; a tap inside one step is both) |
| `input.mouse` | `x, y`, `world [x, y]`, `buttons.left/right/middle/x1/x2 {down, pressed, released}`, `wheel [dx, dy]` |
| `input.touches` | fingers `{id, x, y, phase}`; phase `began`, `moved`, `ended` (an ended finger is listed for the step it lifted) |
| `input.gamepad {pad}` | `buttons_down`, `axes` (-1..1, triggers 0..1); pads 0..3 |
| `input.state` | all of the above, viewport, step, pending events |
| `input.keys` | every key name |

Key names: `A`..`Z`, `0`..`9`, `Space`, `Enter`, `Escape`, `Tab`, `Backspace`, `Left`, `Right`, `Up`, `Down`,
`LeftShift`, `RightShift`, `LeftCtrl`, `LeftAlt`, `F1`..`F12`, `Home`, `End`, `PageUp`, `PageDown`, `Insert`,
`Delete`, `Minus`, `Equals`, `Comma`, `Period`, `Slash`, `Kp0`..`Kp9` ... (`input.keys` lists them). They are
physical positions (USB HID / SDL scancodes): `W` is the key where W is on a US keyboard, whatever the layout.

## Actions

Bind names to sources once and read the name in game code, so keyboard, gamepad and touch all work:

```lua
kinex.input.bind({ action = "jump", sources = { "key:Space", "gamepad:a", "touch:any" } })
kinex.input.bind({ action = "right", sources = { "key:D", "key:Right", "gamepad:leftx+" } })
local a = kinex.input.action({ name = "right" })  -- {value = 0..1, down, pressed, released}
```

Sources: `key:<Key>`, `mouse:left|right|middle|x1|x2`, `gamepad:<button>` (`a b x y back guide start leftstick
rightstick leftshoulder rightshoulder dpup dpdown dpleft dpright`), `gamepad:<axis>+` / `-` (half axis 0..1 of
`leftx lefty rightx righty lefttrigger righttrigger`), `touch:any`. Value = the largest of the sources; `down`
= value >= 0.5. An empty source list removes the action. Project defaults live in `<project>/input.json`:

```json
{ "actions": { "jump": ["key:Space", "gamepad:a"], "left": ["key:A", "gamepad:leftx-"] } }
```

## Script events

```lua
kinex.KeyDown:Connect(function(key) end)              -- "Space", "A", ...
kinex.KeyUp:Connect(function(key) end)
kinex.MouseDown:Connect(function(button, x, y) end)   -- "left", pixels
kinex.MouseUp:Connect(function(button, x, y) end)
kinex.MouseMove:Connect(function(x, y) end)           -- at most once per step (final position)
kinex.Wheel:Connect(function(dx, dy) end)
kinex.Touch:Connect(function(id, phase, x, y) end)    -- "began" | "moved" | "ended"
kinex.Action:Connect(function(name, down, value) end) -- an action went down (true) or up (false)
kinex.UiClick:Connect(function(id, name) end)         -- a UI button was clicked (docs/ui.md)
```

Order inside a step: input events (in the order they happened), UI clicks, then physics, `Touched`,
`Heartbeat`. A key held down does not repeat `KeyDown`. Scripts may bind actions (effect `input.write`);
they can never inject fake input (`input.inject` is not available to scripts).

## Injecting input (tests, agents, replays)

`input.inject {events: [...]}` schedules events; `at` is a step offset (0 = the next step):

```json
{"events": [
  {"type": "tap", "key": "Space"},
  {"type": "key", "key": "D", "down": true, "at": 10},
  {"type": "key", "key": "D", "down": false, "at": 40},
  {"type": "click", "x": 640, "y": 360, "at": 50},
  {"type": "touch", "id": 1, "phase": "began", "x": 100, "y": 600, "at": 60},
  {"type": "pad_axis", "pad": 0, "axis": "leftx", "value": 0.8, "at": 60},
  {"type": "viewport", "width": 1920, "height": 1080}
]}
```

Types: `key {key, down}`, `tap {key}` (down, up one step later), `mouse_move {x, y}`, `mouse_button {button,
down, x?, y?}`, `click {x, y, button?}` (move + down, up one step later), `wheel {dx, dy}`, `touch {id, phase,
x, y}`, `pad_button {pad?, button, down}`, `pad_axis {pad?, axis, value}`, `viewport {width, height}`.

MCP: `playtest_step` takes the same list as `input`, with `at` counted from the first step of that call:

```json
{"steps": 30, "input": [{"type": "tap", "key": "Space", "at": 2}, {"type": "click", "x": 1145, "y": 74, "at": 10}]}
```

`ui.click {id}` clicks a UI element at its centre the same way.

### Recording and replay

`input.record {action: "start"}` keeps every applied event with its step; `input.record {action: "stop"}`
returns them as `[{step, type, ...}]`. Scheduling those events at the same steps (C++:
`InputSystem::schedule(event, step)`; commands: `input.inject` with `at = step - current_step - 1`) in a world
opened from the same project replays the run exactly: the test `input_recorded_run_replays_bit_for_bit` checks
the physics state hash and the whole scene.

## C++

```cpp
d3::World world;  world.open(dir, err);
d3::InputEvent e;  e.type = d3::InputEvent::Type::Key;  e.code = d3::key_code("Space");  e.down = true;
world.input().push_live(e);       // applied at the next step
world.step();
bool held = world.input().key_down(d3::key_code("Space"));
```
