local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 5000 do eng.destroyEntity(eng.createEntity("cd"..i)) end
end
return M
