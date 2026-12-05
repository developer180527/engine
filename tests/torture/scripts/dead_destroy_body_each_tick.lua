local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = eng.findEntity("Body"); if b ~= 0 then eng.destroyEntity(b) end
end
return M
