local M = {}
function M:onStart()
  self.n = 0
  local e = eng.createEntity("v"); for i = 1, 1000 do try("d", eng.destroyEntity, e) end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
