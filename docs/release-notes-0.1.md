# Kinex 0.1 — release notes

Kinex (technical name D3 Engine) 0.1 is the first integrated build: the MVP core plus the feature
branches D3 Physics + cell world, input + text/UI, the "Made with Kinex" splash, JavaScript scripting,
Android and audio, merged on `feat/kinex-0.1` (2026-12-12).

## What is in 0.1

| Area | What you get | Guide |
| --- | --- | --- |
| Core | One command registry for editor, scripts and AI agents; journal with undo/redo/why; scenes as folders of JSON; deterministic fixed step | [specs](specs/2026-12-02-d3engine-design.md) |
| MCP | `kinex --mcp <dir>`: every command is an MCP tool (flat up to 128 commands), screenshots, playtest, predict, file edits outside become commands by author `file` | [mcp.md](mcp.md) |
| 2D rendering | Vulkan sprite renderer, D3 Graphics 2D GPU light (mirrors, glass, haze), 2D+ layers, headless `kinex shot` | [2dplus-layers.md](2dplus-layers.md) |
| Physics | **D3 Physics** is the default backend (Box2D v3 as fallback): sleep, CCD, joints, ropes (glue/detach), soft bodies, wind, `physics.explain`, exact `predict` through `clone()` | [physics.md](physics.md) |
| Cell world | `CellWorld2D` (the ReaBox core): sand, water, gases, heat, pressure, fire, electricity, humidity, reactions, **pumps/conveyors, reactor parts, radiation, decay**; bodies rest on cells, float in liquids, **push water and sand aside**; 18 `cells.*` commands incl. `paint_stroke`, `build_preset` (`reactor`, `small-reactor`), `set_optimization`; `CellChanged` script event | [physics.md](physics.md) |
| Smooth frames | The simulation slows down instead of stuttering; top-right notice «Симуляция замедлена — сложные вычисления (можно включить режим производительности)»; optimization modes off / light (default, exact) / medium / strong / ultra; cell threads (0 = all cores) | [physics.md](physics.md#smooth-frames-the-simulation-slows-down-instead) |
| Input | Keyboard, mouse, touch, gamepad, named actions (`input.json`), deterministic injection and recording | [input.md](input.md) |
| Text and UI | SDF text (Inter embedded, Latin + Cyrillic), world `Text`, screen-space UI with buttons and layouts | [ui.md](ui.md) |
| Splash | "Made with Kinex" (rise, oled, assemble, prism), palettes, `splash.*`, played by `kinex run` and on Android | [splash.md](splash.md) |
| Scripting | **JavaScript** (QuickJS-ng, ES2023, preferred) and Luau side by side, same API and events (Heartbeat, Touched, KeyDown, KeyUp, MouseDown, MouseUp, MouseMove, Wheel, Touch, Action, UiClick, SoundEnded, CellChanged) through one event bus; generated `kinex.d.ts` and `docs/api` | [scripting.md](scripting.md), [api](api/index.md) |
| Audio | D3 Sound core: 2D voices, ISO air absorption, propagation delay, FDN reverb zones, limiter, WAV/Ogg; `audio.*`; exact D3 Physics impact sounds | [audio.md](audio.md) |
| Android | APK (arm64-v8a + x86_64) with the whole engine incl. D3 Physics, JS, audio and the splash | [android.md](android.md) |

## Build and run

Windows (MSVC Build Tools 2026, CMake ≥ 3.25, Ninja, Vulkan SDK):

```bat
git submodule update --init
build.cmd win-debug          :: configure + build + all tests (also win-release, win-asan)
build\win-release\apps\kinex\kinex.exe run templates\sandbox     :: window; Esc quits
build\win-release\apps\kinex\kinex.exe shot templates\ui-demo --out ui.png
build\win-release\apps\kinex\kinex.exe --mcp mygame              :: MCP server for an AI agent
```

D3 Physics (private repository `MatyanKass/D3Physics`, branch `claude/stage0`, built with `566c30f`) is
picked up automatically from `KINEX_D3PHYSICS_DIR`, `external/D3Physics` or `D:\Projects\D3Physics-stage0`;
without it the build falls back to Box2D and `CellWorld2D` is unavailable.

Android: `android\build-android.cmd` → `dist\android\kinex-demo-debug.apk` (SDK `D:\Android\sdk`, JDK
`D:\Android\jdk`); see [android.md](android.md).

Templates: `2d-empty` (JS + Luau box script, light), `2dplus-building`, `sandbox` (cell world),
`ui-demo` (input, text, UI). New project: `project.create {"path":"mygame","template":"sandbox"}`.

## Verified for this release

* Tests: win-debug, win-release and win-asan — see the summary lines below.
* Vulkan validation: 0 errors in `kinex shot --validation` of `templates/sandbox` and `templates/ui-demo` and
  in `kinex run templates/sandbox --validation`.
* Determinism: D3 Physics pile `0xbabf0cafdbf56fd6`; cell world sand + water + fire `0x90beda0842f597f2`
  (same in debug and release with D3 Physics `566c30f`; `light` = `off` and any thread count give the same
  hash).
* Android: the APK plays the splash, then the scene, on the `KinexTest` emulator (x86_64, host GPU).

Test summary (Windows x64, MSVC, GTX 1660, 2026-12-12):

| Preset | Result |
| --- | --- |
| win-debug | 100% tests passed out of 255 |
| win-release | 100% tests passed out of 255 |
| win-asan | 100% tests passed out of 255 |

`kinex run templates/sandbox --frames 600 --report` at 1920x1080 (release, d3graphics2d light, vsync):
frame mean 16.67 ms (p95 17.0, max 18.8), physics + cells 1.2 ms mean (2.0 ms after the splash, p95 2.3),
GPU 0.4 ms, simulation slowed in 0% of frames, 0 validation errors.

## Known issues

* **Cell texture upload waits for the previous frame.** `Renderer2D::update_texture_region` waits on the
  last frame's fence and submits a one-shot copy, so with vsync the frame's "build" time absorbs the vsync
  wait (reported as ~13 ms of `build` at 60 FPS while the frame still holds 16.7 ms). Fine at 60 FPS; a
  per-frame staging ring would remove the stall.
* A single simulation step longer than the whole frame (e.g. a huge cell world in a debug build) still
  makes that frame long: the pacer can drop steps, not split one. The notice appears; the simulation is
  not moved to its own thread yet (cell pressure and heat already use all cores).
* Optimization modes medium/strong/ultra exist in D3 Physics and are selectable, but the in-game settings
  UI for them (with «может немного влиять на поведение» under them) is not built yet — use
  `cells.set_optimization` or `kinex.project.json` `"cells"`.
* Bodies push cells only straight up; gas passes through bodies; no heat exchange between cells and
  bodies; touches with the cell terrain are not `Touched` events.
* A pinned rope end cannot be released (D3 Physics has no unpin); ropes and soft bodies are dropped when
  the body world is rebuilt from the scene.
* Not wired yet from D3 Physics (graphics extras): smoothed cell motion (`d3p_cells_motion`), per-material
  pixel patterns and lighting (`material_info`), cells lit by the 2D light, material icons
  (`assets/icons/` in D3 Physics, SVG/PNG).
* Android: verified on the x86_64 emulator only; arm64 compiles and links but has not run on a phone
  yet; no pre-rotation (the compositor rotates); the packaged project is re-unpacked on every start.
* `predict` does not run the cell world.

## Next steps

* Simulation on a worker thread with interpolated drawing, so even a single long step never blocks a frame.
* Settings screen for the optimization modes (with the warning text for medium..ultra) and a
  "performance mode" button next to the slowdown notice.
* Graphics extras from D3 Physics: motion smoothing, pixel patterns, light on cells, material icons.
* Staging ring for texture uploads; GPU-side cell palette.
