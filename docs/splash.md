---
name: splash
description: The "Made with Kinex" splash played at game start — styles (rise, oled, assemble, prism), palettes, settings in kinex.project.json, splash.* commands, the demo-game line, skipping, kinex run/shot flags and MCP screenshots of a splash frame.
---

# "Made with Kinex" splash

Every game made with Kinex opens with a short splash (about 4 s): MADE WITH / KINEX / a line / the
subtitle ("D3 ENGINE"), then a smooth fade to the background and the game fades in. It is drawn by the
engine itself (2D renderer, SDF text, `d3graphics2d` light), on Windows and Android alike. The looks come
from the HTML prototype `prototypes/splash/index.html` (the owner's chosen designs); timings and easing
curves are the prototype's, only the fade-out starts earlier so a splash stays near 4 s.

Code: `engine/splash` — `splash.h` (settings, palettes, timeline lengths; no GPU), `splash_commands.cpp`
(`splash.*`), `splash_draw.h` (drawing, `Player`, headless shots).

## Styles

| id | name | what happens |
| --- | --- | --- |
| `rise` | Подъём | MADE WITH rises in, KINEX fades in from a blur, the lockup rises, the line draws, the subtitle settles (letter-spacing closes in). |
| `oled` | OLED-след | An accent curtain sweeps down; the text drops in, revealed top-down, with an accent ghost trail behind it like an OLED screen (trail always on). |
| `assemble` | Сборка | Particles fly in from the screen edges (mostly from the sides) with a swirl and assemble KINEX; the crisp word takes over, then the rise. |
| `prism` | Призма · D3 Graphics 2D | Real-time `d3graphics2d` light: a white beam through a dispersive glass prism (ior 1.62, Abbe 6) fans into a spectrum that sweeps across steel KINEX. Always on black. Without the GPU light (raypath backend) a drawn stand-in fan is used. |

Every style is a pure function of time: the frame at `t` is the same on every run and at any frame rate
(30/60/120 FPS only change how often it is sampled). The OLED trail is the timeline replayed a few ms late
(6 ghosts, `trail_length_ms` apart) in the accent colour; a ghost that sits exactly on the text is hidden,
so the text has no tinted edges at rest.

## Settings (`kinex.project.json`, `"splash"`)

```json
"splash": {"enabled": true, "style": "rise", "palette": "graphite",
           "colors": {"bg": "#0a0b0d", "fg": null, "sub": null, "accent": "#78b4ff"},
           "font": "default", "weight": 0.5, "scale": 1, "subtitle": "D3 ENGINE",
           "made_with": true, "line": true, "hold": 0,
           "trail": false, "trail_strength": 0.75, "trail_length_ms": 40,
           "demo_game": false}
```

All fields are optional (absent = the default shown). `palette`: `graphite` Графит, `paper` Бумага,
`oled` OLED, `concrete` Бетон, `sunset` Закат, `mint` Мята, `crimson` Багрянец; `colors` overrides single
colours (`null` = the palette's). `font`: `default` (Inter, embedded) or a project-relative `.ttf/.otf`
used for KINEX (the prototype used Unbounded — drop `Unbounded-Bold.ttf` (OFL) into the project and set
`"font": "fonts/Unbounded-Bold.ttf"` for the closest look); `weight` 0..1 emboldens it. `hold` adds up to
3 s before the fade-out. `trail*` turns the OLED trail on for any style. **`demo_game`** ("D3 —
Demonstration game") adds the bottom line `KINEX: DEMONSTRATION GAME` on any style — for the owner's demo
games such as ReaBox. A broken `splash` block makes the project fail to load with the field named.

## Commands

| Command | What |
| --- | --- |
| `splash.get {}` | settings, `duration`, `outro_start`, `skip_after` |
| `splash.list {}` | styles (id, name, description) and palettes (id, name, colours) |
| `splash.set {any settings field..., reset?}` | change only the given fields (`reset: true` starts from the defaults); undoable, saved by `project.save` |

Scripts: `kinex.splash.set({ style = "oled", demo_game = true })`. MCP: the `splash_get`, `splash_list`,
`splash_set` tools.

## Playing, skipping, frame rate

`kinex run <dir>` plays the splash before the project (the world is already loaded and waits; scripts'
Heartbeat does not run during it). Player input during the splash only skips it: any key, mouse button,
touch or gamepad button **after 1 s** starts a 0.45 s fade to the background. After the splash the game
fades in from the background over 0.4 s — no hard cuts anywhere. `--no-splash` skips it; `"enabled":
false` in the settings turns it off for the project. `--fps 30|60|120` paces frames (quality modes); a
long stall (window drag, first frame) advances the animation by at most 1/20 s, so it slows down instead
of jumping.

## Pictures

```bat
kinex shot --splash prism --time 1.6 --out prism.png              :: defaults
kinex shot mygame --splash rise --time 3 --demo-game --out r.png  :: the project's settings + overrides
```

Options: `--palette ID`, `--demo-game`, `--trail`, `--width/--height`, `--validation`. MCP `screenshot`
(and `render.screenshot`) with `splash: {time, ...overrides}` returns a splash frame instead of the scene,
e.g. `{"splash": {"time": 1.6, "style": "oled", "demo_game": true}}`.

## Cost

The text styles are a few dozen SDF quads (one draw per font); `assemble` draws up to 4,500 particle quads
for its first 2 s; `oled` draws the lockup 7 times. `prism` adds the `d3graphics2d` light pass (about
4-5 ms GPU at 720p on a GTX 1660, wedge method) for the splash's 4 s only.
