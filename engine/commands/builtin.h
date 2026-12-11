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

// All of the above. The manifest is generated from this set.
// layer.set/delete/list, scene.set_lighting, light2p.render/probe (2D+, spec 4.15).
void register_layer_commands(Registry& reg);

// playtest.step/predict/reset, logs.read, render.screenshot (need Context::runtime).
void register_playtest_commands(Registry& reg);

// audio.play/play_at/stop/set_volume/set_bus_volume/set_reverb/list_voices (need Context::audio).
void register_audio_commands(Registry& reg);

void register_builtin_commands(Registry& reg);

}  // namespace d3
