local M = {}
function M:onStart()
  self.n = 0
  try("self", eng.setEntityParent, self.entity, self.entity)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
