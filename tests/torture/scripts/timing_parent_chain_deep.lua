local M = {}
function M:onStart()
  self.n = 0
  local p = eng.createEntity("d0"); for i = 1, 3000 do local q = eng.createEntity("d"..i); eng.setEntityParent(q, p); p = q end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
