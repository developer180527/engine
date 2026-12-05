-- Things that are not entities, where an entity goes.
local M = {}
function M:onStart()
  self.n = 0
  for _, f in ipairs({{}, "Body", 1.5, -1, 0, math.maxinteger, math.mininteger, true, 0/0, eng}) do
    try("fake", eng.getComponent, f, "core.Transform"); try("fake2", eng.destroyEntity, f)
    try("fake3", eng.setEntityParent, self.entity, f); try("fake4", eng.teleport, f, {x = 0, y = 0, z = 0})
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
