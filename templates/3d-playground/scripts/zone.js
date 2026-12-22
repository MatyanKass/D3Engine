// A trigger: tags itself with everybody who came in. Characters are seen like bodies.
const seen = new Set();
script.Touched.connect((other, isSensor) => {
  if (!isSensor) return;
  seen.add("entered:" + kinex.scene.get({ id: other }).entity.name);
  kinex.scene.set({ id: script.Id, tags: [...seen] });
});
