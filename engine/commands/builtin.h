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
void register_builtin_commands(Registry& reg);

}  // namespace d3
