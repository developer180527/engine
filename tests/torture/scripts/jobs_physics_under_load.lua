--@body
-- The body is driven hard every tick (Jolt runs on the engine's jobs) while
-- raycasts, loads and entity churn compete for the same pool.
local M = {}
function M:onStart() self.n = 0; self.made = {} end
function M:onUpdate(dt)
  self.n = self.n + 1
  local e = World.find("Body")
  if e then
    for i = 1, 50 do
      try("impulse", e.applyImpulse, e, math.sin(i) * 5, 20, math.cos(i) * 5)
      try("velocity", e.setVelocity, e, 0, (i % 2 == 0) and 50 or -50, 0)
    end
    if self.n % 10 == 0 then try("teleport", e.teleport, e, 0, 3, 0) end
  end
  for i = 1, 3000 do try("ray", Physics.raycast, {x = i % 20 - 10, y = 10, z = 0}, {x = 0, y = -1, z = 0}, 50) end
  for i = 1, 1000 do Assets.loadMeshAsync("phys" .. self.n .. "_" .. i .. ".mesh") end
  for i = 1, 500 do self.made[#self.made + 1] = World.create("churn" .. self.n .. "_" .. i) end
  while #self.made > 2000 do local x = table.remove(self.made, 1); try("destroy", x.destroy, x) end
end
return M
