---
name: d3-playtest
description: The Kinex (D3 Engine) play-check loop for agents — run the simulation, look, fix, repeat — using playtest_step, predict, screenshot, describe and logs_read instead of asking the human to click through the game. Use after changing gameplay, physics or scripts in a Kinex project.
---

# Playtesting in Kinex

Test the game yourself. Do not ask the human to "try it and tell me" when the tools can show you.

## Tools

- `predict {steps}` — simulate N fixed 60 Hz steps on a **copy** of the world; the scene does not change.
  Use it to answer "will this box fall through the floor?", "does the player reach the ledge?". Physics only:
  scripts do not run in a prediction, so check scripted behaviour with `playtest_step`.
- `playtest_step {steps}` — advance the real playtest simulation by N steps (60 steps = 1 second).
- `screenshot {width, height, region?, grid?, labels?}` — a PNG of the current view. `grid` draws a 1 m grid,
  `labels` marks entity origins and lists them as text. Use a `region` (meters) to zoom in on a problem.
- `describe {id? | region?}` — the world in words: positions in meters, sizes, colliders, who touches whom.
- `logs_read {level: "warn"}` — script errors and engine warnings.
- `undo` / `why` — back out a bad change; see who changed what.

Some builds have no render/physics runtime; then `screenshot`, `playtest_step` and `predict` answer
`Error NotAvailable: ... not available in this build`. Fall back to `describe` and `query`, and say so.

## Loop

1. **State the expectation** in one sentence: "the crate lands on the platform at x 4 m within 1 s".
2. **Predict**: `predict {steps: 60}` and read what it reports.
3. **Look**: `screenshot` (with `grid: true` when distances matter).
4. **Run**: `playtest_step` in small chunks (10-60 steps), screenshot between chunks for anything moving.
5. **Read the logs**: `logs_read {level: "warn"}` after every run.
6. **Fix** the cause with scene_* commands (or the script, for behaviour), then repeat from 2.
   If a fix made things worse, `undo` instead of piling another change on top.

## Tips

- Determinism: the same scene and inputs give the same result, so a bug you saw once will happen again;
  you can bisect by step count.
- Check edges: objects exactly touching, very fast objects (tunnelling), stacks of many bodies.
- Report what you verified and how (steps run, what the screenshot showed), not just "it works".
