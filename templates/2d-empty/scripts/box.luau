-- Box: turns red when something touches it and hops once after one second.
-- Units: meters, seconds, kilograms. kinex.<group>.<command>(params) calls the command registry.
local touches = 0
local time = 0
local hopped = false

script.Touched:Connect(function(otherId, isSensor)
	touches += 1
	if touches == 1 then
		print(`{script.Name} touched entity {otherId}`)
	end
	kinex.scene.set({ id = script.Id, components = { Sprite = { tint = { 0.95, 0.25, 0.2, 1 } } } })
end)

kinex.Heartbeat:Connect(function(dt)
	time += dt
	if not hopped and time >= 1 then
		hopped = true
		kinex.physics.apply_impulse({ id = script.Id, impulse = { 1.5, 5 } })
	end
end)
