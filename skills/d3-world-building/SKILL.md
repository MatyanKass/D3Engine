---
name: d3-world-building
description: How to build good-looking Kinex (D3 Engine) worlds as an agent — never with generator scripts; place things with the world editor commands (scene_*), the model editor or a Blender import, and check every step with a screenshot. Use whenever you create levels, terrain, rooms or object layouts in Kinex.
---

# Building worlds in Kinex

## The rule

**If a script creates or generates the world (terrain, levels, object placement) — stop.**

Worlds put together by generator scripts usually come out bad: uniform, unreadable, with no composition and
nothing a player wants to look at. Do not write a JavaScript or Luau script, a loop of tool calls driven by random numbers,
or any other generator to lay out terrain, levels or props.

Instead:

1. Use the **world editor commands**: `scene_create_entity`, `scene_set`, `scene_delete_entity` (in builds that
   list one tool per group: tool `scene` with `action` `create_entity` / `set` / `delete_entity`; later also
   `tilemap.*`, `scene.place`, `scene.scatter` with preview), placing each important thing deliberately.
2. Use the **model editor**, or make the asset in **Blender** (sprites / atlases rendered there) and import it.
3. **Check with `screenshot` after each step.** Look at the picture, not only at the numbers. If it looks wrong,
   `undo` and try again.

Scripts are for **behaviour** (a door that opens, an enemy that patrols), not for building the world.

## How to place things well

- **Start from the player.** Decide where the player starts, what they see first and where they should go. Put
  the camera there first and take a screenshot of the empty view.
- **Blockout first, details later.** Ground, walls and main platforms as plain shapes; play-check distances
  (jump height, gaps) with `predict`; only then add decoration.
- **Scale.** A character is about 1-2 m tall, a door about 2 m, a step 0.2-0.3 m. Use meters, not pixels.
- **Grid.** Snap main geometry to 0.5 m or 1 m so edges line up; break the grid on purpose for organic things.
- **Composition.** One clear focal point per screen; frame it with darker or larger shapes in the foreground
  (higher `layer`), keep the background calmer.
- **Density.** Group details in clusters with empty space between them. Even spacing everywhere looks generated.
- **Light.** Lights and mirrors (`Light2D`, `Mirror2D`, `Glass2D`) guide the eye: put the brightest spot where the
  player should look or go.
- **Variation by hand.** Rotate, scale and tint a few copies differently; never fill an area with identical copies
  in a row.

## Loop

```
describe / screenshot  ->  place or change 1-5 things  ->  screenshot  ->  keep or undo
```

Use `query` with a `region` to see what is already there before adding more. Use `why` before moving something
the human placed. Save with `project_save` when a step looks right.
