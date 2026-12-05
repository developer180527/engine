local M = {}
function M:onStart()
  self.n = 0
  local a, b = eng.createEntity("ca"), eng.createEntity("cb"); try("a->b", eng.setEntityParent, a, b); try("b->a", eng.setEntityParent, b, a)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
