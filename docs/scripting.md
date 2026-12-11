---
name: scripting-guide
description: The Kinex scripting guide — JavaScript (preferred) and Luau scripts on entities, lifecycle, events, calling commands, physics, determinism, limits, modules, TypeScript, common mistakes and debugging, with full examples in both languages.
---

# Scripting in Kinex

A script gives one entity behaviour: it reacts to events (every simulation step, a touch, later input) and
changes the world by calling **commands** — the same commands the editor, the MCP tools and the agent use. A
script never edits engine objects directly; every change goes through a command, is validated against its
schema, and lands in the journal with the author `script`.

Kinex runs two languages side by side:

| | JavaScript (preferred) | Luau |
|---|---|---|
| Engine | QuickJS-ng 0.18 (ES2023) | Luau 0.748 |
| File | `.js` (script/CommonJS), `.mjs` (ES module), `.cjs` | `.luau`, `.lua` |
| Types | `kinex.d.ts` (generated) — TypeScript compiled outside | Luau type annotations |
| Events | `kinex.Heartbeat.connect(fn)` | `kinex.Heartbeat:Connect(fn)` |
| Modules | `require("./util")`, `import { x } from "./util.mjs"` | `require("scripts/util")` |

Pick by file extension: a `Script` component with `"file": "scripts/box.js"` runs in the JavaScript VM, one with
`"scripts/box.luau"` in the Luau VM. Both see the same API, the same events in the same order, the same limits,
and produce **the same bits** for the same logic (a test runs the same scene logic in both for 10,000 steps).
Prefer JavaScript for new code: it is the language most people and AI models write best, and `kinex.d.ts` gives
editors full completion and type checking. Luau stays fully supported for Roblox-style users.

The complete command reference — every parameter with type, units, range, default; result; errors; effects;
undo; a JS and a Luau example — is generated into [`docs/api/`](api/index.md). Events: [`docs/api/events.md`](api/events.md).

**Never use scripts to generate worlds** (terrain, levels, object layouts). Build worlds with the editor
commands and check them with screenshots: guide topic `world-building` (`skills/d3-world-building`).

## 1. A first script

`templates/2d-empty` has the same box script in both languages. The box turns red when touched and hops once
after one second.

```js
// scripts/box.js
let touches = 0;
let time = 0;
let hopped = false;

script.Touched.connect((otherId, isSensor) => {
  touches += 1;
  if (touches === 1) print(`${script.Name} touched entity ${otherId}`);
  kinex.scene.set({ id: script.Id, components: { Sprite: { tint: [0.95, 0.25, 0.2, 1] } } });
});

kinex.Heartbeat.connect((dt) => {
  time += dt;
  if (!hopped && time >= 1) {
    hopped = true;
    kinex.physics.apply_impulse({ id: script.Id, impulse: [1.5, 5] });
  }
});
```

```lua
-- scripts/box.luau
local touches = 0
local time = 0
local hopped = false

script.Touched:Connect(function(otherId, isSensor)
	touches += 1
	if touches == 1 then
		print(`{script.Name} touched entity {otherId}`)
	end
	kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { 0.95, 0.25, 0.2, 1 } } } })
end)

kinex.Heartbeat:Connect(function(dt)
	time += dt
	if not hopped and time >= 1 then
		hopped = true
		kinex.physics.apply_impulse({ id = script.Id, impulse = { 1.5, 5 } })
	end
end)
```

Attach a script to an entity with the `Script` component (agents: `scene_set`):

```js
kinex.scene.set({ id: 3, components: { Script: { file: "scripts/box.js" } } });
```

## 2. Lifecycle

1. **Load.** When the simulation starts (`kinex run`, `kinex shot`, or the first MCP `playtest_step` /
   `physics_*` call), every entity with a `Script` component gets its script loaded, in entity id order. The
   file's top level runs once: set up state and connect handlers there.
2. **Steps.** Each fixed step (60 Hz): physics moves the bodies → `Touched` events for contacts that began
   this step (lower entity id first) → `Heartbeat(dt)` in every script, in entity id order across both
   languages (for one entity, Luau scripts before JS scripts). `dt` is `1/60` s.
3. **Reload.** The engine re-syncs scripts with the scene and the files (every `playtest_step` call under MCP,
   twice a second in `kinex run`): an entity that got a `Script` component starts its script, an entity that
   lost it (or was deleted) stops, and a script whose file — or a module it uses — changed is reloaded. **A
   reload runs the top level again: the script's variables start over.** Keep state that must survive in the
   scene (components, tags, names), not in script variables.
4. **Errors** never stop the world. A failing top level or handler is reported (`logs_read`, the playtest
   result, `kinex shot` output) and the other handlers still run.

Every script has its own globals: JavaScript runs each script in its own realm, Luau in its own environment.
Two scripts can both declare `let t = 0`. Scripts share nothing but the world: talk between them through the
scene (tags, names, components) or by reading other entities with `kinex.scene.get` / `kinex.scene.query`.

## 3. What a script sees

| | JavaScript | Luau |
|---|---|---|
| Own entity | `script.Id`, `script.Name`, `script.File` | same |
| Any command | `kinex.call("scene.get", { id: 3 })` | `kinex.call("scene.get", { id = 3 })` |
| Per command | `kinex.scene.get({ id: 3 })` | `kinex.scene.get({ id = 3 })` |
| Command list | `kinex.commands()` | `kinex.commands()` |
| Global event | `kinex.Heartbeat.connect(fn)` / `.once(fn)` | `kinex.Heartbeat:Connect(fn)` |
| Entity event | `script.Touched.connect(fn)` | `script.Touched:Connect(fn)` |
| Disconnect | `const c = sig.connect(fn); c.disconnect(); c.connected` | `local c = sig:Connect(fn); c.Disconnect()` |
| Log | `console.log/info/warn/error`, `print` | `print` |
| Modules | `require`, `module.exports`, `import`/`export` (.mjs) | `require` |
| Random | `Math.random()` (seeded) | `math.random()` (seeded) |
| Time | `Date.now()`, `performance.now()` = simulation ms | sum the `dt` of Heartbeat |

Commands take one parameter object and return one result object, exactly as in [`docs/api/`](api/index.md).
Arrays are vectors: `pos: [x, y]` in JS, `pos = { x, y }` in Luau.

### Calling commands and handling failure

A command that fails **throws**. In JavaScript the error message is `"Code: text"` and `e.code` is the stable
code; in Luau the error string starts with the code.

```js
try {
  const door = kinex.scene.get({ id: 42 });
  print(door.entity.name);
} catch (e) {
  if (e.code === "NotFound") print("no door");
  else throw e;
}
```

```lua
local ok, err = pcall(function()
	return kinex.scene.get({ id = 42 })
end)
if not ok then
	if string.find(err, "NotFound", 1, true) then print("no door") else error(err) end
end
```

### What scripts may change

Scripts may use commands whose effects are `scene.write` and `physics.write` (and every read-only command).
A project can narrow that, or add `journal.write`, in `.d3/policy.json`:

```json
{ "script_effects": ["scene.write"] }
```

Anything else — files (`fs.*`), `project.*`, `playtest.*`, `render.screenshot` — is never callable from a
script (`EffectDenied` / `NotAllowedFromScript`). Each page of `docs/api/` says "From scripts: yes / only if the
project allows it / no".

## 4. Events

| Event | Where | Arguments |
|---|---|---|
| `Heartbeat` | `kinex.Heartbeat` | `dt` (s) |
| `Touched` | `script.Touched` | `otherId` (entity), `isSensor` (true when a sensor collider is involved) |

The list is generated: [`docs/api/events.md`](api/events.md) is always current. Input events (keys, pointer,
touch) and UI events are being added by the input module through the same event bus; they will appear there
and in `kinex.d.ts` without changes to your scripts' structure — connect to them the same way
(`kinex.<Event>.connect(...)` / `script.<Event>.connect(...)`).

Handlers may be `async` in JavaScript; a rejected promise is reported like a thrown error. There are no timers
(`setTimeout` does not exist): to do something later, count time in `Heartbeat`.

```js
// A timer without setTimeout.
function after(seconds, fn) {
  let left = seconds;
  const c = kinex.Heartbeat.connect((dt) => {
    left -= dt;
    if (left <= 0) {
      c.disconnect();
      fn();
    }
  });
  return c;
}
after(2, () => print("two seconds of simulation passed"));
```

```lua
local function after(seconds, fn)
	local left = seconds
	local c
	c = kinex.Heartbeat:Connect(function(dt)
		left -= dt
		if left <= 0 then
			c.Disconnect()
			fn()
		end
	end)
	return c
end
after(2, function() print("two seconds of simulation passed") end)
```

## 5. Physics from scripts

Bodies are moved by the physics engine; scripts push them with impulses, change gravity, or ask questions.

```js
// A jump pad: anything that lands on this sensor is thrown up.
script.Touched.connect((otherId, isSensor) => {
  const other = kinex.scene.get({ id: otherId }).entity;
  if (!other.components?.RigidBody2D) return;
  kinex.physics.apply_impulse({ id: otherId, impulse: [0, 8] });  // N*s, Y up
});

// Is there ground below me? (ray from the entity's position, 2 m down)
kinex.Heartbeat.connect(() => {
  const me = kinex.scene.get({ id: script.Id }).entity;
  const [x, y] = me.world.pos;
  const hit = kinex.physics.raycast({ from: [x, y], to: [x, y - 2] });
  if (hit.hit) kinex.scene.set({ id: script.Id, tags: ["grounded"] });
});
```

```lua
script.Touched:Connect(function(otherId, isSensor)
	local other = kinex.scene.get({ id = otherId }).entity
	if not (other.components and other.components.RigidBody2D) then return end
	kinex.physics.apply_impulse({ id = otherId, impulse = { 0, 8 } })
end)

kinex.Heartbeat:Connect(function()
	local me = kinex.scene.get({ id = script.Id }).entity
	local x, y = me.world.pos[1], me.world.pos[2]
	local hit = kinex.physics.raycast({ from = { x, y }, to = { x, y - 2 } })
	if hit.hit then kinex.scene.set({ id = script.Id, tags = { "grounded" } }) end
end)
```

Check the exact parameter and result names of `physics.raycast` and the other commands in
[`docs/api/physics.md`](api/physics.md) — the types in `kinex.d.ts` catch mistakes before you run.

Moving a body by setting `Transform2D.pos` with `scene.set` teleports it (the physics body follows); use
impulses for motion that should collide and bounce.

## 6. Determinism

The same project, seed and inputs give the same world, bit for bit, on every machine (Windows, Linux, Android;
x64 and arm64). Scripts keep that promise if you follow these rules:

- **Use the math library, not operators, for powers.** `Math.pow(x, y)` / `math.pow(x, y)`; the `**` (JS) and
  `^` (Luau) operators use the platform's C library for non-trivial exponents. `Math.sin/cos/tan/asin/acos/atan/
  atan2/exp/log/log2/log10/pow/sqrt/sinh/cosh/tanh/asinh/acosh/atanh/expm1/log1p/cbrt/hypot` (JS) and the
  `math` functions (Luau) are the engine's deterministic implementations.
- **Random comes from the project seed.** `Math.random()` / `math.random()` replay identically. Never seed
  from anything else.
- **Time is simulation time.** In JS `Date.now()`, `new Date()` and `performance.now()` return milliseconds of
  simulation time since the world started (the sum of Heartbeat `dt`), never the wall clock; local-time Date
  methods behave as UTC, and a date string without a zone (`"2020-01-01T10:00"`) is read as UTC. In Luau,
  add up `dt`.
- **No hidden order.** Iterate arrays or sorted keys when the order matters. In Luau `pairs` order is not
  guaranteed — sort keys first; in JS object and `Map` order is insertion order.
- **Do not run past the time budget** (next section): a script that is cut off by the clock depends on the
  machine's speed, and the run stops being reproducible (MCP marks it `deterministic: false`).

## 7. Limits

| Limit | Value | When exceeded |
|---|---|---|
| Time per call (top level, one handler and the promise jobs it queued) | 1000 ms (`kinex run`); 250 ms under MCP, 10 s per `playtest_step` call | the call is stopped with "script exceeded the time budget"; `try`/`pcall` cannot catch it |
| Heap | 256 MB per language VM | "out of memory" error in the script; the VM stays usable |
| Recursion (JS) | ~800 nested calls in release (~150 debug); ~100 on Android | `RangeError: Maximum call stack size exceeded` |
| Value passed to a command | 65,536 values, 4 MB of text, 64 levels | `TypeError` / Luau error before the command runs |
| One log line | 4 KB | truncated |
| Errors kept | newest 256 | older ones dropped (the total is still counted) |

A JavaScript script whose event handler or **promise jobs** run past the budget (an endless loop, an endless
`then` chain) is stopped: it gets no more events until its file is reloaded (a Luau handler is cut off each
time instead). Generic `Array.prototype` methods refuse lengths above 2^24 (`RangeError`), because some of
them loop natively without a budget check.

Do not rely on catching the recursion `RangeError`: how deep JavaScript can recurse depends on the build and
the platform, so a script that recovers from it is not reproducible.

## 8. Sandbox

Scripts cannot touch anything outside the project:

- No files, processes, network, timers or OS access: JavaScript has no `std`/`os` modules (they are not even
  compiled in), no `fetch`/`setTimeout`; Luau has no `io`, `os`, `debug`, `loadstring`.
- No code from strings: in JavaScript `eval` does not exist and `new Function(...)` (and the async/generator
  variants) throw `EvalError`; in Luau `loadstring`/`load` are removed.
- `require`/`import` load only files inside the project folder (absolute paths, `..` out of the project,
  devices are refused).
- No `WeakRef`/`FinalizationRegistry` (they would expose garbage-collection timing).
- `print`/`console` go to the engine log — stdout is the MCP channel.

## 9. Modules

JavaScript, CommonJS (`.js`): `require("./x")` resolves relative to the requiring file, `require("scripts/x")`
relative to the project folder; `.js` is added when there is no extension. Each script has its own module cache.

```js
// scripts/lib/vec.js
exports.add = (a, b) => [a[0] + b[0], a[1] + b[1]];
exports.len = (v) => Math.sqrt(v[0] * v[0] + v[1] * v[1]);

// scripts/mover.js
const vec = require("./lib/vec");
```

JavaScript, ES modules (`.mjs`): the script itself is a module; `import` works the same way (`.mjs`, then `.js`,
is tried when there is no extension) and top-level `await` is allowed.

```js
// scripts/lib/vec.mjs
export const add = (a, b) => [a[0] + b[0], a[1] + b[1]];

// scripts/mover.mjs
import { add } from "./lib/vec.mjs";
```

Luau: `require("scripts/lib/vec")` (project-relative, `.luau` added), returning the module's value. One copy of a
module is shared by all Luau scripts.

When a module file changes, every script that might hold it is reloaded.

## 10. TypeScript

Scripts run as JavaScript; TypeScript is compiled outside the engine, and `kinex.d.ts` types the API:

1. Put `kinex.d.ts` (in every new project from the template; regenerate with `kinex --dump-dts > kinex.d.ts`)
   next to `kinex.project.json`.
2. Write `src/mover.ts`, compile to `scripts/mover.js`, and point the `Script` component at the `.js` file:

```json
// tsconfig.json
{
  "compilerOptions": {
    "target": "ES2023", "lib": ["ES2023"], "module": "commonjs",
    "strict": true, "rootDir": "src", "outDir": "scripts"
  },
  "include": ["src", "kinex.d.ts"]
}
```

```bash
npx tsc            # or: npx esbuild src/mover.ts --outfile=scripts/mover.js --format=cjs
```

`"lib": ["ES2023"]` without `"DOM"` keeps browser globals (`document`, `window`) out of completion — they do not
exist in Kinex. With plain JavaScript, `// @ts-check` at the top of a file (and a `jsconfig.json` like the one in
the template) gives the same checking in VS Code without compiling.

## 11. Common mistakes

| Symptom | Cause | Fix |
|---|---|---|
| `InvalidParams: params.components.Sprite.tint: ...` | wrong field name, type or array length | read the command's page in `docs/api/`; let `kinex.d.ts` check it |
| `TypeError: cannot pass a function to a command` | a function, `undefined` in an array, `NaN`/`Infinity` or a cycle in the params | pass plain data |
| `EffectDenied` | the command needs an effect scripts of this project may not use | use another command or allow it in `.d3/policy.json` (only `journal.write` can be added) |
| `NotAllowedFromScript` | `project.*` from a script | that is the agent's or the editor's job |
| state resets "randomly" | the script was reloaded (file or module edited) | keep durable state in the scene |
| different result on another machine | `**`/`^`, wall-clock time, unsorted `pairs`, a budget cut | see section 6 |
| `script exceeded the time budget` | a long or endless loop in one call | spread work over Heartbeats |
| `ReferenceError: setTimeout is not defined` | no timers | count `dt` in Heartbeat (section 4) |
| `EvalError: creating code from strings ... is disabled` | `eval`/`new Function` | write the code directly |
| JS handler never runs | connected inside a branch that did not run, or `disconnect()` called | connect at top level; check `c.connected` |
| Luau `attempt to call a nil value (method 'connect')` | JS-style call in Luau | Luau uses `:Connect(fn)`; JS uses `.connect(fn)` |

## 12. Debugging

- **Read the errors.** Every error names the file, line and entity: `scripts/box.js:7: NotFound: entity 9 not
  found (entity 3 'Box')`. Agents: `logs_read {level: "warn"}`, or the `script_errors` of `playtest_step`.
- **Print.** `print(...)` / `console.log(...)` go to the log (objects are shown as JSON in JS).
- **Step and look.** Agents: `playtest_step` a few steps, then `describe` / `screenshot` / `scene_get`; fix
  and step again (guide topic `playtest`). Humans: `kinex run <project>`; scripts reload on save.
- **Ask why.** `why {id}` lists the commands (with their authors) that changed an entity — script changes
  are author `script`.
- **Type-check** before running: `npx tsc --noEmit` with `kinex.d.ts` (or `// @ts-check` in VS Code).

## 13. A complete example: a coin counter

A sensor coin that disappears when the player touches it, and a counter that shows the score in its name.
Entities: the player (id 2, dynamic body), coins with a sensor `Collider2D` and this script, a "Score" entity
(id 20).

```js
// scripts/coin.js — on every coin
const SCORE_ID = 20;
const PLAYER_ID = 2;
let taken = false;

script.Touched.connect((otherId) => {
  if (taken || otherId !== PLAYER_ID) return;
  taken = true;
  const score = kinex.scene.get({ id: SCORE_ID }).entity;
  const n = Number((score.tags ?? []).find((t) => t.startsWith("score:"))?.slice(6) ?? 0) + 1;
  kinex.scene.set({ id: SCORE_ID, name: `Score ${n}`, tags: [`score:${n}`] });
  kinex.scene.delete_entity({ id: script.Id });  // the coin's script stops with it
});
```

```lua
-- scripts/coin.luau — on every coin
local SCORE_ID = 20
local PLAYER_ID = 2
local taken = false

script.Touched:Connect(function(otherId)
	if taken or otherId ~= PLAYER_ID then return end
	taken = true
	local score = kinex.scene.get({ id = SCORE_ID }).entity
	local n = 1
	for _, t in score.tags or {} do
		if string.sub(t, 1, 6) == "score:" then n = tonumber(string.sub(t, 7)) + 1 end
	end
	kinex.scene.set({ id = SCORE_ID, name = `Score {n}`, tags = { `score:{n}` } })
	kinex.scene.delete_entity({ id = script.Id })
end)
```

The score lives in the scene (a tag), so it survives script reloads and is visible to `describe`, `why` and
the other scripts.
