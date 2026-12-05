--@body
-- The body is driven hard every tick (Jolt runs on the engine's jobs) while
-- raycasts, loads and entity churn compete for the same pool.
local M = {}
function M:onStart() self.n = 0; self.made = {} end
function M:onUpdate(dt)
  self.n = self.n + 1
  local e = eng.findEntity("Body")
  if e ~= 0 then
    for i = 1, 50 do
      try("impulse", eng.applyImpulse, e, {x = math.sin(i) * 5, y = 20, z = math.cos(i) * 5})
      try("velocity", eng.setVelocity, e, {x = 0, y = (i % 2 == 0) and 50 or -50, z = 0})
    end
    if self.n % 10 == 0 then try("teleport", eng.teleport, e, {x = 0, y = 3, z = 0}) end
  end
  for i = 1, 3000 do try("ray", eng.raycast, {origin = {x = i % 20 - 10, y = 10, z = 0}, direction = {x = 0, y = -1, z = 0}, max_distance = 50}) end
  for i = 1, 1000 do eng.requestMesh("phys" .. self.n .. "_" .. i .. ".mesh") end
  for i = 1, 500 do self.made[#self.made + 1] = eng.createEntity("churn" .. self.n .. "_" .. i) end
  while #self.made > 2000 do local x = table.remove(self.made, 1); try("destroy", eng.destroyEntity, x) end
end
return M
