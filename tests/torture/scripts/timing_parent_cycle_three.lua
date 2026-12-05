local M = {}
function M:onStart()
  self.n = 0
  local a, b, d = eng.createEntity("ca"), eng.createEntity("cb"), eng.createEntity("cc"); eng.setEntityParent(a, b); eng.setEntityParent(b, d); try("c->a", eng.setEntityParent, d, a)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
