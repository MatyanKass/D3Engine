// @ts-check
// Box: turns red when something touches it and hops once after one second.
// The JavaScript twin of box.luau: point the box's Script component at
// "scripts/box.js" to use it instead (same behaviour, same bits).
// Units: meters, seconds, kilograms. kinex.<group>.<command>(params) calls the
// command registry; kinex.d.ts (next to kinex.project.json) types all of it.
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
