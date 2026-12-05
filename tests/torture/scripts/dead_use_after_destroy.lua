local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.e = eng.createEntity("victim") end
  if self.n == 10 then eng.destroyEntity(self.e) end
  if self.n > 11 and self.n < 15 then
    for name, f in pairs(eng) do
      if type(f) == "function" and name ~= "destroyEntity" then try("dead:"..name, f, self.e, 1, 1, 1) end
    end
    try("dead:setComponent", eng.setComponent, self.e, "core.Transform", {})
    try("dead:setEntityParent", eng.setEntityParent, self.e, self.entity)
    try("parent to dead", eng.setEntityParent, self.entity, self.e)
  end
end
return M
