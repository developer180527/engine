local M = {}
function M:onStart()
  self.n = 0
  local e = eng.createEntity("x"); eng.setComponent(e, "core.Transform", {}); eng.destroyEntity(e); eng.setComponent(e, "core.Transform", {position={x=1,y=2,z=3}}); eng.setEntityParent(e, self.entity)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
