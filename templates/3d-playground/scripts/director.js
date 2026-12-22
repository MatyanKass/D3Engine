// The start of the 3D playground: what the physics3d.* commands make is not saved with the
// scene, so a script asks for it every time the world starts. X right, Y up, metres.
const id = (name) => kinex.scene.query({ name, limit: 1 }).entities[0].id;
const p3 = kinex.physics3d;

// A car drives through a wall of bricks, brakes behind it and stops.
const car = id("Car");
p3.vehicle_add({ id: car, preset: "rally" });
p3.breakable_set({ id: id("Wall"), brick: [0.25, 0.1, 0.12] });
p3.vehicle_drive({ id: car, throttle: 1 });

// Water in the basin; the raft floats by its density.
p3.water_set({ center: [24, 0, 0], size: [8, 8], cell: 0.25, level: 0.8, bottom: 0 });

// A door that a motor opens by one radian, and a flag in the wind.
p3.joint_add({
  kind: "hinge", a: id("Door"), b: id("Post"), anchor: [-14.85, 1, 0], axis: [0, 1, 0],
  limits: [0, 1], motor_speed: 0.5, motor_force: 100,
});
p3.cloth_add({ at: [-15, 4, 6], width: 1.5, height: 1, nx: 13, ny: 9, pin: "left" });
p3.wind_set({ velocity: [4, 0, 1], gust: 0.3 });

let braking = false;
kinex.Heartbeat.connect(() => {
  if (braking) return;
  const z = kinex.scene.get({ id: car }).entity.components.Transform3D.pos[2];
  if (z < 4) return;
  p3.vehicle_drive({ id: car, throttle: 0, handbrake: 1 });
  braking = true;
});
