local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then try("self", eng.destroyEntity, self.entity); try("after", eng.getComponent, self.entity, "core.Transform"); try("name", eng.getEntityName, self.entity) end
end
return M
