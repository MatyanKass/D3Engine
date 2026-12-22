# 2D physics in Kinex

Kinex runs 2D physics behind one interface, `IPhysics2D` (`engine/physics2d/physics2d.h`), at a fixed
step (60 Hz by default, `physics_hz` in `kinex.project.json`). Units: meters, seconds, kilograms, radians;
X right, Y up. The contract for backend writers is in [physics-backend.md](physics-backend.md).

## Backends

| Name | What | Default |
| --- | --- | --- |
| `d3physics` | [D3 Physics](https://github.com/MatyanKass/D3Physics) (own engine of the D3 family): soft-step solver, sleep, CCD, joints, ropes and soft bodies (XPBD), wind and drag, the cell world, words that explain contacts. Deterministic with its own math; `clone()` gives an exact copy for `predict`. | yes, when the build has it |
| `box2d` | Box2D v3.1.1, rigid bodies and colliders only. | fallback |

A project picks one with `"physics_backend"` in `kinex.project.json`; without it the default is used:
`d3physics` if this build has D3 Physics, else `box2d` (`default_physics_backend()`, `physics.info` shows it).
In a running session: `project.set_physics_backend {"backend":"box2d"}` (undoable, saved by `project.save`).

Both backends pass the same contract tests (`tests/test_physics_conformance.cpp`, 16 cases each).

### Building with D3 Physics

`build.cmd` turns it on by itself when it finds the sources, in this order: the `KINEX_D3PHYSICS_DIR`
environment variable, `external/D3Physics`, `D:\Projects\D3Physics-stage0`. By hand:

```bat
cmake --preset win-release -DKINEX_WITH_D3PHYSICS=ON -DKINEX_D3PHYSICS_DIR=D:/Projects/D3Physics-stage0
```

Use D3 Physics branch `claude/stage0` at `af17f8f` or newer (Kinex 0.1 is built and tested with `566c30f`:
tile sleep, optimization modes, humidity, bodies displacing cells, machines and reactor presets, radiation). The D3 Physics
CMake reuses a `d3core` target if the parent defines one; Kinex does not (it compiles only selected
D3 Graphics files and adds their include folders directly), so D3 Physics brings its own header-only
`d3core`. The one header first|last|both repositories have, `d3/core/math.h`, is identical in both.

## Components

`RigidBody2D` (type static/dynamic/kinematic, mass, damping, fixed rotation, bullet, initial velocity) and
`Collider2D` (box or circle, friction, restitution, density, sensor) work on first|last|both backends. A collider
without a body is static; a collider-only child of a body is a part of that body (compound bodies).

`CellWorld2D` — a cell world (D3 Physics only):

| Field | Default | Meaning |
| --- | --- | --- |
| `width`, `height` | 256, 144 | cells (8..2048 a side, at most 1 048 576 cells) |
| `cell_size` | 0.05 | m per cell |
| `materials` | `standard` | air, wall, sand, water, ice, steam, oil, wood, fire, smoke, iron, molten iron, copper, nichrome, battery+, battery-, hydrogen, oxygen |
| `seed` | 1 | random choices come from a hash of (x, y, tick, seed): same seed, same world |
| `ticks_per_step` | 1 | cell ticks per physics step, 0 = paused |
| `movement`, `levels`, `pressure`, `heat`, `electricity`, `reactions`, `rules`, `humidity`, `machines` | all on | parts of the tick (`reactions` = phase changes and burning, `rules` = contact reactions between materials, `machines` = pumps, conveyors, turbines, reactor parts, decay) |
| `heat_speed` | 1 | conduction multiplier (physical heat is slow at cm scale; games use 10..100) |
| `ambient_k` | 293.15 | K |
| `couple_bodies` | on | solid/powder cells hold bodies, liquids float them, gas pressure pushes them |

The entity's world position is the lower-left corner of cell (0, 0); cells: x right, y up. The first|last|both
entity (id order) with `CellWorld2D` runs. Changing size, cell size, seed, materials or ambient starts an
empty world; the other fields apply live. Cell contents are simulation state: they are not saved with
the scene (a script paints the start, see `templates/sandbox`).

Each physics step: cell ticks, then the coupling forces (terrain boxes rebuilt when solid/powder cells
change, Archimedes force and drag from liquid cells, push from gas pressure differences), then the
body step. Bodies weigh **per metre of depth** next to cells: water is 1000 kg per m² of area, so a
0.6 m ball floats half-sunk at about 140 kg.

Drawing: the cells are one sprite with a nearest-sampled texture `pixel:cells/<id>`; each frame only the
rectangle that changed since that renderer's first|last|both frame is uploaded (`Renderer2D::update_texture_region`).
The palette is converted on the CPU for that rectangle only (air is transparent, gases see-through).

## Commands

Common (first|last|both backends): `physics.info`, `physics.get_gravity`, `physics.set_gravity`, `physics.apply_impulse`,
`physics.raycast`. They need a running world (`kinex run`, `kinex shot`, MCP playtest); MCP starts it for them.

D3 Physics extras (other backends answer `Unsupported`; not undoable — they change the running simulation):

| Command | Does |
| --- | --- |
| `physics.explain {a, b}` | words: how two bodies touch (normal, gap, impulses, holding/sliding) or why they do not collide |
| `physics.joint_add {kind, a, b, anchor?, anchor_b?, length?, motor_speed?, max_torque?, limits?}` | `revolute` (hinge, motor, limits), `weld`, `distance`, `rope`; remade automatically when an edit recreates a body |
| `physics.joint_remove {joint}` | |
| `physics.rope_add {from, to, segments?, mass?, compliance?, pin_first|last|both?, pin_last?, attach_first?, attach_last?}` | XPBD rope; collides with bodies, drawn as lines; an end may be pinned in place or glued to an entity's body (it follows the body and pulls on it; re-glued when an edit recreates the body) |
| `physics.rope_detach {rope, end?: first|last|both}` | unglues glued ends (default both): the rope hangs free and stops pulling; pinned ends stay pinned |
| `physics.soft_add {shape: ball|sheet, at, radius?, points?, pressure?, width?, height?, nx?, ny?, mass?, compliance?}` | soft ball that keeps its area, or a jelly sheet |
| `physics.extras_clear` | removes ropes and soft bodies |
| `physics.wind_set {velocity?, gust?, gust_length?, gust_period?, air_density?, drag?}` | wind with gusts, quadratic drag on bodies, ropes and soft bodies |
| `physics.extras` | joints, ropes, soft bodies, particles, wind |

Cells (`cells.*`, need a running `CellWorld2D`; coordinates are cells unless `"units":"m"`):

| Command | Does |
| --- | --- |
| `cells.info` | size, cell size, origin, materials (name, state, color), phases, ticks |
| `cells.paint {material, at, radius?, units?}` | round brush |
| `cells.erase {at, radius?, units?}` | brush of air |
| `cells.fill {material, from, to, units?}` | rectangle |
| `cells.read {at, units?}` | material, temperature (K), pressure (atm; `pressureAt`: gas pressure, or the weight of the liquid/powder above), humidity, radiation; pumps/conveyors: direction, what they carry |
| `cells.stats` | ticks, cells per state and material, mass, heat, state hash, terrain boxes |
| `cells.set_temperature {from, to, kelvin, units?}` | temperature field (hot gas = high pressure) |
| `cells.step {ticks}` | tick now, also while paused |
| `cells.set_phases {movement?, levels?, pressure?, heat?, electricity?, reactions?, rules?, humidity?, machines?, ticks_per_step?}` | edits `CellWorld2D` via `scene.set` (undoable, saved) |
| `cells.paint_stroke {material, from, to, radius?, units?}` | brush along a drag segment: pumps and conveyors face along the drag (call per segment) |
| `cells.set_direction {from, to?, direction}` | turn pumps/conveyors: `up`, `right`, `down`, `left` |
| `cells.set_slowness {from, to?, slowness}` | carriers move every slowness+1 ticks (0..15) |
| `cells.set_control {channel, value}` | machine control channel 0..15 (control rods 0 = out .. 1 = in); answers turbine energy and power |
| `cells.set_pressure {from, to, atm}` | gas pressure of the gas cells in a rectangle |
| `cells.set_humidity {from, to, humidity}` | humidity 0..1 |
| `cells.build_preset {preset}` | `reactor` (rea-box plant) or `small-reactor`; the CellWorld2D takes the preset's size, cell size and heat speed (scene.set: saved, undoable) |
| `cells.set_optimization {optimization?, threads?}` | project setting, see below; works without a running world |

### Speed: threads and optimization modes

`kinex.project.json` `"cells": {"threads": 0, "optimization": "light"}` (both optional; these are the
defaults). `threads`: workers for gas pressure and heat, 0 = all cores; the result is the same bit for bit
for any count. `optimization`: `off` (every cell every tick), `light` (default: 16x16 tiles where nothing can
change sleep; the same bits as `off`), `medium`, `strong`, `ultra` (heat, humidity, liquid levels, pressure
passes and gas movement run less often: faster, but **может немного влиять на поведение** — it may change
behaviour a little; `cells.set_optimization` answers `exact: false` and that note for them). Change it with
`cells.set_optimization` (undoable, saved by `project.save`); the running world follows at once.

Everything is in the registry, so the same names are MCP tools (`cells_paint`, `physics_rope_add`) and Luau
calls (`kinex.cells.paint{...}`). Scripts may use them under the default policy (effect `physics.write`).

## Examples

Luau (the top of `templates/sandbox/scripts/sandbox.luau`):

```lua
kinex.cells.fill({ material = "wall", from = { 0, 0 }, to = { 255, 7 } })
kinex.cells.fill({ material = "sand", from = { 20, 8 }, to = { 90, 40 } })
kinex.cells.fill({ material = "water", from = { 154, 8 }, to = { 229, 40 } })
kinex.cells.set_temperature({ from = { 108, 28 }, to = { 126, 30 }, kelvin = 900 })  -- wood catches fire
kinex.physics.rope_add({ from = { -2, 3 }, to = { 2, 3 }, segments = 20, pin_last = true })
kinex.physics.wind_set({ velocity = { 4, 0 }, gust = 2 })
```

MCP: `cells_paint {"material":"water","at":[1.5,2],"units":"m","radius":4}`, then `screenshot`;
`physics_explain {"a":3,"b":2}` answers why the crate does (not) rest on the floor.

New project with a cell world: `project.create {"path":"mygame","template":"sandbox"}`.

## Determinism

Recorded hashes (Windows x64 MSVC = Linux GCC for D3 Physics):

* D3 Physics pile of 24 bodies, 300 steps: `0xbabf0cafdbf56fd6` (`tests/test_physics_d3.cpp`).
* Box2D pile: `tests/test_physics.cpp`.
* Cell world, sand + water + burning wood, 128×96, 600 ticks: `0x90beda0842f597f2` (`tests/test_cells.cpp`;
  re-checked with D3 Physics `566c30f`, all phases on: unchanged, because this scene has no wet porous cells and
  no machines; debug = release). `light` = `off` and any thread count give the same hash
  (`cells_light_optimization_and_threads_are_exact`).

Ropes, soft bodies and wind are part of the D3 Physics state hash when present.

## Sounds

With D3 Physics, impacts (and slides) are exact: the backend sends D3 Physics' own `emitSoundEvents`
(impulse along the normal, approach speed, contact point, shape sizes) to the audio engine through
`D3PhysicsSoundBridge`; each event names the entities of the two touching colliders (a collider-only
child of a compound body, like `Touched`; the cell terrain is no entity). This runs only when something
listens (an `AudioSource {impact: true}` or `AudioListener.physics_sounds`), only reads the world (the
state hash is the same with and without sound), and never in a `clone()` (`predict` is silent). Box2D
impacts are approximated by Sim from begin contacts. See [audio.md](audio.md#physics-sounds).

## Smooth frames: the simulation slows down instead

In `kinex run` the fixed steps of a frame get a **wall-time budget**: 65% of the frame interval
(`kSimBudgetShare`, `sim_step_budget_s()` in `engine/runtime/sim_pacer.h`) of the `--fps` target, else of
the display's refresh rate — 10.8 ms at 60 FPS, 21.7 ms at 30, 5.4 ms at 120. The steps that are due run
while the next one (predicted at the mean cost of this frame's steps) still fits; at least one runs every
frame. What does not fit is **dropped** (one step of backlog is carried to the next frame, so jitter costs
nothing): the game runs slower than real time, but frames keep their pace and never bunch several heavy
steps together. Steps stay fixed `dt`, so the simulation is exactly as deterministic as before; only how
many run per frame changes. `kinex shot`, MCP playtests (`playtest_step`) and `World::step` are not paced.

While the simulation is slowed the game shows, top-right over the game (not during the splash), on a dark
semi-transparent backing (19 px at 1080p, scaled with the window):

> Симуляция замедлена — сложные вычисления (можно включить режим производительности)

"Slowed" turns on when over the last 0.5 s less than 90% of the wanted simulation time ran, and off after
1 s without dropped time, so the notice does not flicker. A frame longer than 0.25 s (window dragged,
debugger) is a hitch: its backlog is dropped as before and it does not count. Each episode is logged once
(`simulation slowed down: 53% of real time ...`, then `simulation back at full speed after 2.4 s`).
`kinex run <dir> --frames N --report` adds a line with the share of game frames that were slowed and the
effective simulation speed.

Testing: `kinex run <dir> --sim-cost-ms 30` adds 30 ms of busy wall time to every fixed step (an
artificially heavy simulation) to see the slowdown and the notice.

## Limits (today)

* Cells and bodies: bodies push cells only straight up (a sinking crate raises the water, sand piles on a
  crate; a crate pressed sideways does not plough sand), gas passes through bodies, no heat between cells and
  bodies; touches with the cell terrain are not `Touched` events (the terrain is no entity).
* Moving the cell world, turning `couple_bodies` off or removing it no longer restarts the body world: the
  terrain moves (`CellBodies::setOrigin`) or is taken out (`removeTerrain`); everything else keeps going.
* Rope ends can be glued to bodies and detached again, but a pinned end cannot be released (D3 Physics
  has no unpin), and soft bodies cannot be glued. Ropes and soft bodies are lost when the world is rebuilt.
* Cells are not lit by the D3 Graphics 2D light and do not cast shadows.
* `predict` copies the bodies with `clone()` but does not run the cell world.

## Next for ReaBox (designed, not built yet)

How the owner's ReaBox wishes fit the pieces above:

* **Quality modes** (30 FPS "battery" default / 60 / 120 with extra effects): a project field
  `render_quality` plus `cells.set_quality`; the cell world keeps its own fixed tick (60 Hz) and the
  modes only change how often frames are drawn and which effects run (trail, light on cells).
* **Light on cells**: the cell texture becomes a `LightMap2D`-style occluder for d3graphics2d; the top
  surface layer gets a small brightening pass; fire/lava get an emissive palette channel (palette
  alpha > 1 = emissive). The upload path (dirty rectangles) stays the same.
* **Smoothed motion**: once D3 Physics exposes `d3p_cells_motion` (dx/dy per cell), the image becomes
  two textures (material + motion) and a small shader draws a cell between old and new position with a
  short trail; until then frames show cells at their tick positions.
* **Ultra zoom**: upload and draw only the visible cell rectangle at high zoom (the dirty rectangle is
  intersected with the camera view).
* **Inspect and tools**: `cells.read` already returns a cell; an `around` option will add the 8
  neighbours' temperatures; heat/cool/current on one cell = `cells.set_temperature` on a 1×1 rectangle
  (current needs a D3 Physics call to drive a cell's potential).
* **Brush grid** (1×1, 2×2, ...): a `grid` parameter on `cells.paint` snapping `at` to multiples.
* **Map size presets**: `CellWorld2D.width/height` presets (small 256×144, medium 512×288, large 1024×576)
  in the sandbox template and `project.create`.
