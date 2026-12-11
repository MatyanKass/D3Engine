---
name: d3-scripting
description: How an agent writes Kinex (D3 Engine) gameplay scripts — prefer JavaScript with the generated kinex.d.ts, call commands through kinex.<group>.<command>, react to Heartbeat/Touched, stay deterministic and inside the limits, and debug with playtest_step and logs_read. Use whenever you create or change a .js/.mjs/.luau script in a Kinex project.
---

# Writing Kinex scripts

Scripts give an entity behaviour. They react to events and change the world only through **commands** (the
same ones you call as MCP tools). Full guide: guide topic `scripting-guide` (`docs/scripting.md`). Every command
with parameters, units, ranges, errors and JS + Luau examples: `docs/api/<group>.md`; events: `docs/api/events.md`.

## Rules

1. **Never generate worlds with scripts.** Levels, terrain, object layouts are built with `scene_*` tools and
   checked with `screenshot` — read guide topic `world-building`. Scripts are for behaviour.
2. **Prefer JavaScript** (`scripts/<name>.js`) for new scripts. Use Luau (`.luau`) only when the project
   already uses it or the human asks. Both have the same API and give the same results.
3. **Write against `kinex.d.ts`** (in the project root; regenerate with `kinex --dump-dts > kinex.d.ts`). Start
   files with `// @ts-check`. Do not guess parameter names: look them up in `kinex.d.ts` or `docs/api/`.
4. **Keep durable state in the scene** (tags, names, components). Editing a script or a module reloads it and
   its variables start over.
5. **Stay deterministic**: `Math.pow(x, y)` not `x ** y` (Luau: `math.pow`, not `^`); `Math.random()` is
   seeded — never seed it yourself; time = sum of Heartbeat `dt` (`Date.now()` is simulation time too); no wall
   clock exists.
6. **No long loops in one call.** One call (top level or one handler) has a budget (250 ms under MCP); spread
   work across Heartbeats. There are no timers: count `dt`.

## Skeleton

```js
// @ts-check
// scripts/door.js — opens (moves up 2 m) when the player touches it.
const PLAYER_ID = 2;
let opening = false;
let lifted = 0;

script.Touched.connect((otherId) => {
  if (otherId === PLAYER_ID) opening = true;
});

kinex.Heartbeat.connect((dt) => {
  if (!opening || lifted >= 2) return;
  const step = Math.min(1.0 * dt, 2 - lifted);  // 1 m/s
  lifted += step;
  const pos = kinex.scene.get({ id: script.Id }).entity.world.pos;
  kinex.scene.set({ id: script.Id, components: { Transform2D: { pos: [pos[0], pos[1] + step] } } });
});
```

Attach it: `scene_set {id, components: {Script: {file: "scripts/door.js"}}}`.

| JavaScript | Luau |
|---|---|
| `kinex.Heartbeat.connect((dt) => {...})` | `kinex.Heartbeat:Connect(function(dt) ... end)` |
| `script.Touched.connect((otherId, isSensor) => {...})` | `script.Touched:Connect(function(otherId, isSensor) ... end)` |
| `kinex.physics.apply_impulse({ id: script.Id, impulse: [0, 5] })` | `kinex.physics.apply_impulse({ id = script.Id, impulse = { 0, 5 } })` |
| `try { ... } catch (e) { e.code === "NotFound" }` | `pcall(...)`, error string starts with the code |
| `const lib = require("./lib/vec")` / `import ... from "./x.mjs"` | `local lib = require("scripts/lib/vec")` |

## What scripts may not do

- Call `project.*`, `playtest.*`, `render.*`, file commands (`NotAllowedFromScript` / `EffectDenied`). Default
  allowed effects: `scene.write`, `physics.write`, and every read-only command (`.d3/policy.json` can narrow it).
- Use `eval`, `new Function`, `setTimeout`, `fetch`, files, `os`/`std`, `WeakRef`: they do not exist or throw.
- `require`/`import` outside the project folder.

## Check your work (do not ask the human to click)

1. `playtest_step {steps: 60}` — runs the scripts; the result lists `script_errors` (file:line, entity).
2. `logs_read {level: "warn"}` — script errors and `print`/`console.log` output.
3. `scene_get` / `describe` / `screenshot` — did the behaviour happen? `why {id}` shows which commands (author
   `script`) changed an entity.
4. Fix, `playtest_step` again (the edited file is reloaded automatically). Use `playtest_reset` to start over.

Error format: `scripts/door.js:12: NotFound: entity 9 not found (entity 4 'Door')` — file, line, message,
and the entity whose script failed. A `TypeError`/`RangeError` keeps its name; `InvalidParams` names the
exact field (`params.components.Transform2D.pos`).
