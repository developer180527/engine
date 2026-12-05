local M = {}
function M:onStart()
  self.n = 0
  eng.destroyEntity(self.entity)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
