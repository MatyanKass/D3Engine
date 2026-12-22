# Sound (D3 Sound in Kinex)

Every action is a registry command (`audio.*`), so the editor, scripts and AI agents over MCP use
the same API. What makes the sound is a **backend**, chosen per project:

| Backend | What it is | Use it when |
|---|---|---|
| `mixer` (default) | the DSP of the D3SoundMC mod ported to C++ and adapted to 2D | always there, cheapest; rooms are set by hand with `AudioZone` |
| `d3sound` | the [D3 Sound](https://github.com/MatyanKass/D3Sound) library: the level itself shapes the sound | walls should muffle, caves should echo |

`"audio_backend": "d3sound"` in `kinex.project.json`, or `project.set_audio_backend {"backend": "d3sound"}`
in a running session (undoable). `audio.backends` lists what this build has. A project that asks for
a backend the build lacks plays with `mixer` and a warning. Clips, components, commands, voices,
priorities and `SoundEnded` are the same with both.

## The level shapes the sound: `d3sound`

Nothing has to be set up. Colliders (not sensors) and the cell world become acoustic geometry:

* a wall between the sound and the listener makes it quieter and duller; with a doorway or an edge
  nearby the sound comes around the corner;
* every place echoes by its size, shape and material: open ground hardly, a room shortly, a cave long;
* things that move (crates, doors, lifts, whatever a script moves, scales or spawns) muffle too, but do not
  make the engine measure the rooms again; what a script has left alone for a while is part of the level again;
* a sound is not muffled by its own body or a parent's collider, nor by the listener's. One that has sunk up to
  0.3 m into the ground or a wall (steps, hits) sounds from its surface.

A 2D level has no depth, so the engine assumes one: shapes go through the whole depth, and the slice
is closed in front and behind at `pan_depth + 1` m. How hard those two planes are follows the level:
where walls surround a point on most sides they reflect, in the open they absorb. Three ways to
correct the result:

| What | How |
|---|---|
| material of a wall | component `SoundMaterial {"surface": "wood"}` on the entity or its parent: `concrete` (default), `stone`, `brick`, `plaster`, `wood`, `glass`, `metal`, `tile`, `ice`, `earth`, `sand`, `snow`, `carpet`, `curtain`, `foam`, `plant`. Moving bodies are `wood` by default; cells use their own material |
| echo of a place | `AudioZone`: inside the box the preset decides how hard the front and back planes are; `none` = no echo, `wet` scales it. The walls of the level still count |
| echo of the whole level | `audio.set_reverb`; `none` (default) = by the shape of the level, `wet: 0` = no echo |

A top-down level is a slice too: a walled yard sounds like a room, so give it an `outdoor` zone.
In 2D+ scenes sprites of the wall layer (the thickest one that casts shadows, or the listener's)
are walls as well; a sprite with a picture is not, its outline is unknown.

**Measured head.** By default directions come from a computed head: left and right are clear, above and
below are weak. `"audio_head": "sfx/head.bin"` in `kinex.project.json` plays direct sound through ears
measured on a dummy head instead: copy `sadie-d1-48k.bin` and its two licence files from
`native/assets/hrtf` of D3 Sound into the project. For headphones; on speakers leave it out. The
`mixer` backend ignores it with a warning.

Cost: rooms are computed on one or two worker threads while a device is open. A headless world
(playtests, `kinex shot`) does no acoustics at all. Everything farther than about 120 m from the
listener is left out. Moving things under 0.3 m are not heard as obstacles. On the game thread a step costs
about 0.3 ms per 1000 colliders. A change of the level itself is built there too: 2-9 ms for 3000 tiles;
a 2048x2048 cell world of rubble takes up to 0.1 s, so there it is done every few seconds at most.

Build it with `-DKINEX_WITH_D3SOUND=ON` and a checkout of MatyanKass/D3Sound in `external/D3Sound`
(or `-DKINEX_D3SOUND_DIR=<its native folder>`).

Differences from `mixer`: the head shadow and the delay between the ears come from a head model, so
the balance left/right is not the equal-power pan below; the loudness by distance is the same law.
Only positioned `sfx` sounds echo. `AudioSource.spatial` is read when the sound starts; `mixer` also follows a
change while it plays.

## What you hear with `mixer`

For a positioned (spatial) sound at distance `d` from the listener:

| Stage | What it does |
|---|---|
| Pan | equal power: `pan = dx / sqrt(dx² + dy² + pan_depth²)`, left `cos`, right `sin` of `(pan + 1)·π/4`, so L² + R² = 1 at every angle |
| Distance | `min_distance / d` (full volume inside `min_distance`), fading smoothly to silence over the last 20 % before `max_distance` |
| Air | ISO 9613-1 absorption at 20 °C / 50 %: far sounds lose their highs (seven octave bands 125 Hz–8 kHz + a shelf above 8 kHz), not just level |
| Delay | sound travels at the speed of sound (`propagation_delay`, on by default), plus up to 0.66 ms between the ears; moving sources glide (Doppler-safe 60 ms smoothing) |
| Reverb | 8-line Hadamard FDN with octave-fitted decay; presets `none`, `small_room`, `hall`, `cave`, `outdoor`; unit energy per unit send |
| Output | buses `music`, `sfx`, `ui` → `master` → 1 ms look-ahead limiter (never above 0.95) → 48 kHz stereo, 10 ms blocks |

Music and UI sounds (`audio.play`, or `spatial: false`) keep their stereo image and skip pan,
distance, air and delay. Only the `sfx` bus feeds the reverb.

Formats: WAV (PCM 8/16/24/32-bit, float 32/64) and Ogg Vorbis, any sample rate (converted to
48 kHz once, when loaded). Long music: `stream: true` decodes Ogg Vorbis progressively. Paths
are project-relative and cannot leave the project folder.

## Components

```json
{"name": "Campfire",
 "components": {
   "Transform2D": {"pos": [4, 0]},
   "AudioSource": {"clip": "sfx/fire_loop.ogg", "loop": true, "volume": 0.8,
                   "min_distance": 1, "max_distance": 30}}}
```

| Component | Fields (defaults) |
|---|---|
| `AudioSource` | `clip`, `volume` 1, `pitch` 1, `loop` false, `spatial` true, `min_distance` 1 m, `max_distance` 50 m, `bus` `sfx`/`music`/`ui`, `priority` 128 (0–255), `autoplay` true, `stream` false, `impact` false, `impact_impulse` 2 N·s |
| `AudioListener` | `propagation_delay` true, `physics_sounds` false, `pan_depth` 2 m. Without one, the first camera listens |
| `AudioZone` | `preset` `small_room`, `half` [5, 5] m, `wet` 1. While the listener is inside the box, the room tail uses this preset (smallest zone wins) |

An `AudioSource` with `autoplay` starts when the world runs and follows its entity. With
`impact: true` it does not autoplay: it plays on every physics impact of the entity, louder for
harder hits (`volume × impulse / impact_impulse`, capped at `volume`).

## Commands

| Command | Params | Result |
|---|---|---|
| `audio.play` | `clip`, `volume`, `pitch`, `loop`, `bus`, `priority`, `stream`, `entity` | `{voice}` (not positioned) |
| `audio.play_at` | same + `pos` [x, y] or `entity`, `min_distance`, `max_distance` | `{voice}` |
| `audio.stop` | one of `voice`, `entity`, `all`; `fade` (s, default 0.05) | `{stopped}` |
| `audio.set_volume` | `voice`, `volume`, optional `pitch` | `{voice}` |
| `audio.set_bus_volume` | `bus` (`master`, `music`, `sfx`, `ui`), `volume` | `{bus, volume, previous}` |
| `audio.set_reverb` | `preset`, `wet` (0–2) — the room outside every `AudioZone` | `{preset, active}` |
| `audio.backends` | — | `{default, project_backend, available, backend}` (works without a running world) |
| `audio.list_voices` | — | `{voices, max_voices, reverb, buses, device}` |

They (except `audio.backends`) need a running world (`kinex run`, or a playtest under MCP; the MCP server starts the
simulation for them) and fail with `NoAudio` otherwise. Errors: `InvalidParams`, `NotFound` (no such
file or voice), `BadAudio` (cannot decode), `VoiceLimit`, `NoProjectRoot`.

Over MCP (agents), the same calls are tools `audio_play`, `audio_play_at`, …:

```json
{"name": "audio_play_at", "arguments": {"clip": "sfx/explosion.wav", "pos": [12, 3], "max_distance": 80}}
```

## Scripts (Luau)

```lua
-- scripts/door.luau
local creak = kinex.audio.play_at({clip = "sfx/creak.wav", entity = script.Id}).voice

kinex.SoundEnded:Connect(function(voice, entity, reason)
  -- reason: "ended" | "stopped" | "stolen"
  if voice == creak then
    kinex.audio.play({clip = "ui/done.wav", bus = "ui"})
  end
end)

script.Touched:Connect(function(other)
  kinex.audio.set_bus_volume({bus = "music", volume = 0.3})  -- duck the music
end)
```

`kinex.SoundEnded` fires once per voice, in every script, after the step in which it finished.
Scripts may use `audio.*` by default (effect `audio.write`; a project's `.d3/policy.json` can
take it away).

## Voices and priorities

At most 64 voices play in a running world (the engine itself supports up to 1024). When all
are busy, a new sound steals the oldest of the lowest-priority voices if its own priority is at
least as high; otherwise `audio.play` fails with `VoiceLimit`. Stolen voices fade out in 10 ms and
end with reason `stolen`. Voices that nobody can hear (beyond `max_distance`, volume 0) keep
their place in time but cost no DSP.

## Physics sounds

Physics reports impacts to the sound engine through `ContactSound` (`engine/audio/contact_sound.h`):
position, impulse, approach speed, body sizes and the materials' sound speed and damping.

* **D3 Physics** knows exact impulses and materials: its backend forwards `d3::phys::emitSoundEvents`
  through `D3PhysicsSoundBridge` (`engine/audio/d3physics_sound_bridge.h`) and reports
  `emits_contact_sounds() == true`. Entities are those of the touching colliders (the cell terrain
  is `kNoEntity`); sensors make no sound; nothing is computed while nobody listens, and a `clone()`
  (`predict`) is silent. Slides are delivered too; the engine plays impacts only.
* **Box2D** has no sound events: Sim turns begin contacts into impacts, with the approach speed from
  the bodies' velocities before the step and the pair's effective mass (an approximation).

An entity with an `AudioSource {impact: true}` plays its clip. With `AudioListener.physics_sounds`,
impacts without a clip are synthesized like D3 Physics' `impactVoice` (a struck free bar:
f₁ = 0.1028·c/size, overtones ×2.756, ×5.404, ×8.933, decay π·f·loss): steel rings, wood knocks.

## Output and tests

`kinex run` opens the default output device (SDL3 audio stream, 48 kHz stereo float, 10 ms
blocks; `--no-audio` to stay silent). Headless worlds (`kinex shot`, MCP playtests) render the
audio and drop it, so voices end on time and `SoundEnded` still fires. `AudioEngine::render()`
renders offline, bit for bit the same every run (tests compare two renders byte by byte).

The audio thread never allocates or locks: the game thread sends complete voice parameters
through a lock-free ring, room and headphone designs through triple buffers; finished voices come
back through a second ring before their clips are released.

`tests/test_audio_backends.cpp` runs the same checks on every backend; `tests/test_audio_d3sound.cpp`
measures walls, doorways, caves, zones, moving bodies and cells with `d3sound`.

`tests/test_audio.cpp` checks, on rendered PCM: the pan law at eight angles, the distance and air
curve, FDN RT60 (T30 within 10 %) and unit energy, the limiter ceiling under 1e4 spikes, resampler
SNR, bit-exact offline renders, finite output with NaN/huge input, voice stealing, WAV/OGG
loading and streaming, the physics hook, commands, `SoundEnded`, and 128 voices for 10 s under
20 % of real time.
