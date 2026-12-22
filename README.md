# Kinex

Kinex (technical name: D3 Engine) is a game engine where a human and an AI agent are equal users:
every action is a command in one registry, and the MCP tools, Luau API, editor buttons and help are
generated from it. Stage 1 is 2D. Design: [`docs/specs/2026-12-02-d3engine-design.md`](docs/specs/2026-12-02-d3engine-design.md).

Status: **0.1** (what is in it, how to build and run, known issues: [`docs/release-notes-0.1.md`](docs/release-notes-0.1.md)) — core, command registry
with journal/undo/why, 2D scene stored as a folder of JSON files, SDL3 window, Vulkan 2D sprite renderer (window or headless), D3 Physics (default; Box2D v3 as fallback) with a
cell world (sand, water, gases, heat, fire), JavaScript and Luau scripts in a sandbox, input, text/UI, audio, splash, Android.
2D light: the D3Graphics `d3graphics2d` GPU light transport (mirrors, glass, haze) composited over the sprites;
`--light raypath` selects a simple CPU fallback. MCP server over stdio (`kinex --mcp`) with live screenshot,
playtest and predict tools.

## Build (Windows)

Requirements: MSVC Build Tools (2026 / v18), CMake ≥ 3.25, Ninja, Vulkan SDK (glslangValidator, validation
layers). Dependencies are fetched by CMake (FetchContent, exact tags: SDL 3.2.28, Box2D v3.1.1, Luau 0.748,
nlohmann/json 3.11.3, doctest 2.4.11, stb at a pinned commit (stb_truetype, stb_vorbis 1.25), QuickJS-ng v0.18.0); `build.cmd` uses a local mirror in `D:\Projects\_deps` when it exists.
D3Graphics (Vulkan context, VMA, stb) is a git submodule:

```bat
git submodule update --init
```

```bat
build.cmd win-debug      :: configure + build + run tests
build.cmd win-release
```

or manually from a "x64 Native Tools" prompt:

```bat
cmake --preset win-debug
cmake --build --preset win-debug
ctest --preset win-debug
```

Engine code is compiled with `/fp:strict` (no fast-math, no FMA contraction): simulation must be bit-identical
across Windows and Android. Use `d3::detmath::sin/cos/sqrt`, `d3::Rng` and `d3::FixedClock` in simulation code.

## CLI

```bat
kinex --version
kinex --dump-manifest > manifest.json
kinex --dump-dts > kinex.d.ts        :: script API types (also copy to templates/2d-empty)
kinex --dump-docs docs/api          :: API reference pages
kinex run templates/2d-empty [--light g2d|raypath] [--validation] [--no-splash] [--fps 60]  :: window, Esc to quit
kinex shot templates/2d-empty --out shot.png --steps 120 [--width 1280 --height 720]  :: headless PNG
kinex shot --splash prism --time 1.6 --out splash.png  :: a frame of the "Made with Kinex" splash
kinex --mcp <project_dir>      :: MCP server on stdio for AI agents, confined to project_dir
```

Connect it to Claude Code with `claude mcp add kinex -- <path>\kinex.exe --mcp <project_dir>`; tools, naming
and the security model are described in [`docs/mcp.md`](docs/mcp.md). Agent skills live in `skills/`
(also served by the MCP `guide` tool).

Logs go to stderr; stdout is reserved for machine output (manifest, MCP).

Scripts (`Script` component) are JavaScript (ES2023 on QuickJS-ng 0.18: `.js`, `.mjs`, `.cjs`) or Luau (`.luau`);
the extension picks the VM. Both see `kinex.call(name, params)` and `kinex.<group>.<command>(params)` for every
registry command and the same events (`kinex.Heartbeat.connect(dt => ...)`, `script.Touched.connect(...)`; Luau
`:Connect`), sandboxed (no files/OS, no `eval`/`loadstring`, `require`/`import` only inside the project) and
deterministic (seeded random, simulation-time clock, engine math). Errors read `file:line: message (entity N 'Name')`.
Guide: [`docs/scripting.md`](docs/scripting.md). Generated API reference: [`docs/api/`](docs/api/index.md)
(`kinex --dump-docs docs/api`); TypeScript declarations: `kinex --dump-dts > kinex.d.ts` (checked in; tests fail
when either is stale).

Input (keyboard, mouse with world position, multi-touch, gamepads, named actions; injectable and replayable):
[`docs/input.md`](docs/input.md). Text and UI (SDF fonts with Cyrillic, world `Text`, screen-space panels,
labels, buttons, stacks; `templates/ui-demo`): [`docs/ui.md`](docs/ui.md). The "Made with Kinex" splash played at
game start (styles, palettes, demo-game line, `splash.*` commands): [`docs/splash.md`](docs/splash.md).

`manifest.json` (all commands, their parameter schemas, effects, undo support) is checked in; a test fails if it
is out of date. Regenerate it with the command above after changing a command.

## Layout

```
engine/core       log, detmath, rng, fixed clock, hash64, paths
engine/commands   registry, schema validator, journal (undo/redo/why), built-in commands
engine/scene      entity tree, components, scene, JSON folder (de)serialization, describe
engine/script     ScriptHost: Luau + JavaScript (QuickJS-ng) VMs, shared event bus, effect policy, generated docs/d.ts
engine/physics2d  IPhysics2D, backend list by name, D3 Physics and Box2D v3 backends (fixed 60 Hz, state hash)
engine/cells      CellWorld2D cell world (ICellSim; D3 Physics implementation), cells.* commands
engine/audio      sound: shared voices/components/SDL3 output, backends `mixer` (2D, default) and `d3sound`, audio.* (docs/audio.md)
engine/render2d   Vulkan sprite renderer, ILight2DBackend (d3graphics2d via g2d_bridge, CPU ray-path fallback), PNG I/O
engine/light2p    2D+ light CPU reference (layers as slabs, light maps), scene bridge
engine/platform   SDL3 window and input
engine/input      input events, per-step state, actions, injection/recording, input.* commands
engine/text       TrueType -> SDF glyph atlas (stb_truetype), UTF-8 text layout
engine/ui         UI layout (anchors, stacks), buttons, ui.* commands, text/UI quads
engine/splash     "Made with Kinex" splash: settings, splash.* commands, styles drawn as a function of time
assets/fonts      Inter Regular (SIL OFL 1.1), embedded as the default font
engine/runtime    World (project + physics + scripts, fixed step), headless shot
engine/mcp        MCP stdio server, tools generated from the registry, guide (embedded skills)
skills            agent skills (Claude Code SKILL.md format)
apps/kinex        command-line app
templates/2d-empty  demo: floor, boxes, ball, mirror, glass, beam light, one script
templates/2dplus-building  2D+ reference: a building in cross-section, lamp inside, window, sun
templates/sandbox  cell world (D3 Physics): sand heap, water basin, burning wood, a crate and a floating ball
templates/ui-demo  input actions, world text, UI panel/menu/buttons, a script reacting to clicks
external/D3Graphics git submodule (branch feat/2d-light)
tests             doctest unit tests
cmake             flags and dependencies
```

Units: meters, seconds, kilograms, radians. 2D axes: X right, Y up, layer = draw order.

2D+ (layers with depth, light with a depth axis, shadows between layers): first version on the CPU, see
[`docs/2dplus-layers.md`](docs/2dplus-layers.md); `kinex_light2p shot|bench` renders the reference scene and prints
timings ([`docs/perf/2026-12-08-cpu-baseline.md`](docs/perf/2026-12-08-cpu-baseline.md)).

Linux: `cmake --preset linux-release` (Vulkan headers + glslangValidator; Mesa llvmpipe is enough to run the GPU
tests) or `cmake --preset linux-headless` (no renderer, no Vulkan).

Physics backends are chosen by name (`"physics_backend"` in `kinex.project.json`; default `d3physics` when the build
has D3 Physics, else `box2d`). Backends, components, `physics.*` extras and `cells.*`: [`docs/physics.md`](docs/physics.md);
the contract for a backend: [`docs/physics-backend.md`](docs/physics-backend.md). `build.cmd` builds D3 Physics when it
finds its sources (`KINEX_D3PHYSICS_DIR`, `external/D3Physics` or `D:\Projects\D3Physics-stage0`).

Sound backends are chosen the same way (`"audio_backend"`: `mixer`, the default, or `d3sound`, where walls muffle and
caves echo by their geometry): [`docs/audio.md`](docs/audio.md). `build.cmd` builds `d3sound` when it finds its sources
(`KINEX_D3SOUND_DIR`, `external/D3Sound/native` or `D:\Projects\D3Sound\native`).

## License

Apache-2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). Kinex (D3 Engine), author MatyanKass.
