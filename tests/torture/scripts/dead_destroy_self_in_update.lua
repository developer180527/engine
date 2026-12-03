local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then try("self", self.entity.destroy, self.entity); try("after", self.entity.getTransform, self.entity); try("name", self.entity.name, self.entity) end
end
return M
