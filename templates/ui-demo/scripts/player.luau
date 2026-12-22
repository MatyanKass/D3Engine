-- Player: actions from input.json move and jump the box; menu buttons count clicks in the top bar.
local clicks = 0

kinex.Action:Connect(function(name, down)
	if name == "jump" and down then
		kinex.physics.apply_impulse({ id = script.Id, impulse = { 0, 6 } })
	end
end)

kinex.Heartbeat:Connect(function(dt)
	local dir = kinex.input.action({ name = "right" }).value - kinex.input.action({ name = "left" }).value
	if dir ~= 0 then
		kinex.physics.apply_impulse({ id = script.Id, impulse = { dir * 0.25, 0 } })
	end
end)

kinex.UiClick:Connect(function(id, name)
	clicks += 1
	kinex.scene.set({ id = 12, components = { UiText = { text = `Kinex UI — счёт: {clicks} ({name})` } } })
end)
