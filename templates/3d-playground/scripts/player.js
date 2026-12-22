// A character walks through the zone and jumps once a second.
const p3 = kinex.physics3d;
const me = script.Id;
p3.character_add({ id: me, speed: 3 });
p3.character_move({ id: me, move: [0, 0, 1] });

let time = 0;
kinex.Heartbeat.connect((dt) => {
  time += dt;
  p3.character_move({ id: me, jump: time % 1 < 0.1 });
});
