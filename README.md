# Kinex

Kinex (technical name: D3 Engine) is a game engine where a human and an AI agent are equal users:
every action is a command in one registry, and the MCP tools, Luau API, editor buttons and help are
generated from it. Stage 1 is 2D. Design: [`docs/specs/2026-12-02-d3engine-design.md`](docs/specs/2026-12-02-d3engine-design.md).

Status: v0.0.1 skeleton — core, command registry with journal/undo/why, 2D scene stored as a folder of JSON files.
MCP server over stdio. Window, rendering, physics and scripting come next.

## Build (Windows)

Requirements: MSVC Build Tools (2026 / v18), CMake ≥ 3.25, Ninja. Dependencies are fetched by CMake
(FetchContent, exact versions).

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
kinex --mcp <project_dir>      :: MCP server on stdio for AI agents, confined to project_dir
```

Connect it to Claude Code with `claude mcp add kinex -- <path>\kinex.exe --mcp <project_dir>`; tools, naming
and the security model are described in [`docs/mcp.md`](docs/mcp.md). Agent skills live in `skills/`
(also served by the MCP `guide` tool).

`manifest.json` (all commands, their parameter schemas, effects, undo support) is checked in; a test fails if it
is out of date. Regenerate it with the command above after changing a command.

## Layout

```
engine/core       log, detmath, rng, fixed clock, hash64, paths
engine/commands   registry, schema validator, journal (undo/redo/why), built-in commands
engine/scene      entity tree, components, scene, JSON folder (de)serialization, describe
engine/mcp        MCP stdio server, tools generated from the registry, guide (embedded skills)
skills            agent skills (Claude Code SKILL.md format)
apps/kinex        command-line app
tests             doctest unit tests
cmake             flags and dependencies
```

Units: meters, seconds, kilograms, radians. 2D axes: X right, Y up, layer = draw order.

## License

Apache-2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). Kinex (D3 Engine), author MatyanKass.
