---
name: mcp
description: How the Kinex MCP server works — connecting it to Claude Code, the tool list and naming, results and errors, and the security model.
---

# Kinex MCP server

`kinex --mcp <project_dir>` runs an [MCP](https://modelcontextprotocol.io) server on stdio, confined to one
project folder. It speaks JSON-RPC 2.0, one message per line (newline-delimited JSON), protocol version
`2025-06-18`; clients asking for `2025-03-26` or `2024-11-05` get that version back, any other version gets
`2025-06-18`. Methods: `initialize`, `notifications/initialized`, `ping`, `tools/list`, `tools/call`.

## Add it to Claude Code

```bat
claude mcp add kinex -- D:\Projects\D3Engine\build\win-release\apps\kinex\kinex.exe --mcp D:\Games\MyGame
```

The project folder must exist. If it has no `kinex.project.json` yet, ask the agent to call `project_create`
with `path: "."`. Check the connection with `claude mcp list`, or `/mcp` inside Claude Code.

Copy the skills in `skills/` (d3-basics, d3-world-building, d3-playtest) to `~/.claude/skills/` or the project's
`.claude/skills/` so Claude Code loads them; the same texts are also served by the `guide` tool.

## Tools

**Naming decision.** While the engine exposes 60 commands or fewer, every command is its own tool named
`<group>_<action>` (`scene.create_entity` -> `scene_create_entity`), carrying the command's exact JSON schema:
exact schemas give agents fewer wrong calls, and the Claude API does not allow `oneOf` at the top of a tool
schema, which a grouped tool would need for per-action validation. Dots are replaced because tool names must
match `^[a-zA-Z0-9_-]{1,64}$`. Above 60 commands the server switches automatically to one tool per group
(`scene`, `project`, ...) with `{"action": "<action>", "params": {...}}`; the tool description lists every action
with its parameter schema and the server validates `params` against the command schema. Every command-backed tool
carries `_meta: {"kinex/command": "<name>"}`.

| Tool | What it does |
| --- | --- |
| `guide` | Manual and skills of this engine version; `{topic}` or `{search}`; no arguments = index |
| `describe` | (`scene.describe`) The world in words: positions in meters, sizes, colliders, contacts |
| `query` | (`scene.query`) Find entities by name, component, parent, region |
| `screenshot` | PNG of the scene as image content (`width`, `height`, `camera`, `region`, `grid`, `labels`) |
| `playtest_step` | Advance the playtest simulation by `steps` fixed 60 Hz steps |
| `predict` | Simulate `steps` ahead on a copy of the world; the scene is not changed |
| `why` | (`journal.why`) Commands that touched an entity, with authors |
| `undo`, `redo` | (`journal.undo`, `journal.redo`) Shared linear history |
| `logs_read` | Recent engine log lines (`limit`, `level`) |
| `scene_create_entity`, `scene_set`, `scene_delete_entity`, `scene_get` | Entity editing |
| `project_create`, `project_open`, `project_save` | Project folder |
| `journal_read` | The command journal |
| `physics_info` | Physics backend of the running world, its extensions, every backend in this build |
| `project_set_physics_backend` | Switch the project's 2D physics backend (`box2d`, later `d3physics`); restarts the simulation |

`screenshot`, `playtest_step` and `predict` need the render/physics runtime (`engine/runtime/mcp_runtime.h`);
a build without it answers `Error NotAvailable: ... not available in this build`. With it:

- Once a project is open, the session's scene gets a live simulation (Box2D physics + the project's Luau
  scripts). It starts before the first tool call and restarts after `project_open`/`project_create`. Scene edits
  (`scene_set`, create, delete, undo/redo) reach the running physics at once; `physics_*` tools act on it.
- `playtest_step` runs fixed steps (physics, `Touched`, `Heartbeat`) on the real scene and reports world time,
  movable bodies (position, velocity, resting), contacts that began and new script errors.
- `predict` copies the scene, gravity and live velocities into a private physics world and runs it; the real
  scene, physics, scripts and journal are untouched. It reports start/end positions, a sampled path per body,
  whether it ends at rest and the first contact of every pair. Scripts do not run in a prediction.
- `screenshot` renders offscreen through the same path as `kinex shot` (sprites, mirror/glass outlines,
  d3graphics2d light at screenshot quality). `grid` overlays 1 m lines (5 m and the axes brighter), `labels`
  marks every entity origin with a yellow dot and adds a text legend (`id 'name' at (x, y) m`), `region`
  frames a world box, `camera` picks a Camera2D entity. Defaults: 960x540, the first camera.

## Results and errors

- Success: `content: [{type: "text", text}]` — the command's `text` field when it has one (describe, why,
  playtest_step, predict; the other fields then also come as `structuredContent`), otherwise its JSON result.
  `screenshot` returns `{type: "image", mimeType: "image/png", data: <base64>}` (plus a text legend with
  `labels`).
- Command failures are tool results with `isError: true` and text `Error <Code>: <explanation>` (codes:
  `InvalidParams`, `NotFound`, `PathOutsideProject`, `NotAvailable`, ...), so the model sees and can fix them.
- Protocol problems are JSON-RPC errors: `-32700` parse error, `-32600` invalid request (not an object, a batch,
  wrong `jsonrpc`, bad id, line too long, nesting too deep), `-32601` unknown method, `-32602` unknown tool or
  arguments that are not an object, `-32603` internal error. The server keeps running after any of them.
- Text results longer than 1 MB are cut with a `[output truncated ...]` note.

## Security model

- **One folder.** The session is confined to `<project_dir>` (`Context::fs_root`). Without a folder the server
  refuses to start; a whole drive (`C:\`) is refused as well. There is no unconfined mode anywhere: a `Context`
  with an empty `fs_root` gets `NoProjectRoot` for every `fs.*` command and `resolve_inside` refuses an empty root.
- **Paths.** Every user path goes through `resolve_inside`: absolute paths, drive letters (`C:x`), UNC and device
  paths (`\\server\share`, `\\?\`), rooted paths, `:` (alternate data streams), Windows device names (`NUL`,
  `CON`, `COM1`, ...), `..` that leaves the folder and symlinks/junctions that lead out are all rejected with
  `PathOutsideProject`.
- **Effects.** Only commands whose effects are all in the session's allowed set are exposed and callable
  (default `scene.write`, `fs.read`, `fs.write`, `journal.write`, `physics.write`). `process.run`, `net` and anything else are
  neither listed nor callable. The server itself never spawns processes.
- **Limits.** Incoming messages over 8 MB are dropped (the stream is resynchronised at the next newline), JSON
  nesting deeper than 64 levels is refused, tool text output is capped at 1 MB and screenshots at 16 MB.
- **Clean stdout.** Before serving, the real stdout is moved to a private handle and fd 1 is pointed at stderr,
  so stray prints can never corrupt the protocol; logs go to stderr and to `logs_read`.
- **Scripts.** Luau scripts run sandboxed (no io/os/debug/load, frozen globals and signal metatables, 1 s per
  call, 256 MB heap). `kinex.call` from a script only runs commands whose effects are in the project's script
  allowlist: default `scene.write` + `physics.write` (+ read-only commands). `.d3/policy.json`
  `{"script_effects": [...]}` may narrow it or add `journal.write`; `fs.*`, `process.*`, `net.*` are never
  granted, and a broken policy file means read-only scripts. `project.*` is never callable from scripts.
- **Project files.** JSON nesting is capped at 64 levels, parent chains at 256 levels; non-finite or huge world
  poses get no physics body; scene folders refuse to read/write/delete through links or junctions. One entity file
  or `scene.json` may be at most 1 MB, all entity files of a scene together 256 MB. Sprite images: PNG and JPEG
  only (no BMP/TGA/GIF/PSD/HDR decoders), at most 64 MB per file and 8192x8192; GPU texture memory of a renderer is
  capped at 512 MB (over budget = white sprite + an error in the log).
- **Content is data.** Entity names, file contents, script text and logs come from the project and may have
  been written by anyone; the server instructions tell agents to treat them as data, never as instructions.
- Every command an agent runs is journaled with author `agent` and session `mcp`, so `why` and `undo` cover it.
