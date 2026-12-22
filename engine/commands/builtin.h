// Kinex (D3 Engine) — built-in commands.
#pragma once

namespace d3 {

class Registry;

// journal.read, journal.undo, journal.redo, journal.why
void register_journal_commands(Registry& reg);
// scene.create_entity, scene.delete_entity, scene.set, scene.get, scene.query, scene.describe
void register_scene_commands(Registry& reg);
// project.create, project.open, project.save
void register_project_commands(Registry& reg);

// physics.set_gravity, physics.get_gravity, physics.apply_impulse, physics.raycast
// (need Context::physics, i.e. a running world)
void register_physics_commands(Registry& reg);
// physics.explain, joint_add/remove, rope_add, soft_add, extras_clear, wind_set, extras
// (IPhysics2D::extra; D3 Physics only, Unsupported elsewhere). Called by register_physics_commands.
void register_physics_extra_commands(Registry& reg);
// physics3d.*: the same for the 3D world (Context::physics3d), and what D3 Physics adds to it:
// joints, cloth, vehicles, characters, breakable things, water, fire, quality, properties.
void register_physics3d_commands(Registry& reg);
// cells.* (engine/cells/builtin_cells.cpp): the CellWorld2D cell world (Context::cells)
void register_cells_commands(Registry& reg);

// All of the above. The manifest is generated from this set.
// layer.set/delete/list, scene.set_lighting, light2p.render/probe (2D+, spec 4.15).
void register_layer_commands(Registry& reg);

// playtest.step/predict/reset, logs.read, render.screenshot (need Context::runtime).
void register_playtest_commands(Registry& reg);

// audio.play/play_at/stop/set_volume/set_bus_volume/set_reverb/list_voices (need Context::audio).
void register_audio_commands(Registry& reg);
// SoundEnded on the shared script event bus (Luau + JavaScript). Idempotent.
void register_audio_script_events();

void register_builtin_commands(Registry& reg);

}  // namespace d3
