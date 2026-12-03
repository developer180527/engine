local M = {}
function M:onStart()
  self.n = 0
  try("self", self.entity.setParent, self.entity, self.entity)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
