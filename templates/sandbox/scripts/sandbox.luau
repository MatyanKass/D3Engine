-- Sandbox: paints a small cell world (D3 Physics, the ReaBox core) and keeps sand falling.
-- Cells: x right, y up, (0, 0) = lower-left cell; 256 x 144 cells of 6.25 cm.
-- A wall floor and sides, a sand heap (the crate lands on it), a water basin (the ball floats),
-- a wood stack set on fire. Bodies in a cell world weigh per metre of depth: the ball (140 kg on
-- 0.28 m^2, half as dense as water) floats, the crate (700 kg on 0.36 m^2) rests on the sand.
local cells = kinex.cells

cells.fill({ material = "wall", from = { 0, 0 }, to = { 255, 7 } })
cells.fill({ material = "wall", from = { 0, 0 }, to = { 3, 143 } })
cells.fill({ material = "wall", from = { 252, 0 }, to = { 255, 143 } })
cells.fill({ material = "sand", from = { 20, 8 }, to = { 90, 40 } })
cells.fill({ material = "wall", from = { 150, 8 }, to = { 153, 50 } })
cells.fill({ material = "wall", from = { 230, 8 }, to = { 233, 50 } })
cells.fill({ material = "water", from = { 154, 8 }, to = { 229, 40 } })
cells.fill({ material = "wood", from = { 108, 8 }, to = { 126, 30 } })
-- Set the top of the wood stack above its ignition point (573 K): it burns down from there.
cells.set_temperature({ from = { 108, 28 }, to = { 126, 30 }, kelvin = 900 })

local time, drops = 0, 0
kinex.Heartbeat:Connect(function(dt)
	time += dt
	if time >= 0.25 then
		time -= 0.25
		drops += 1
		cells.paint({ material = "sand", at = { 30 + (drops * 37) % 60, 130 }, radius = 2 })
	end
end)
