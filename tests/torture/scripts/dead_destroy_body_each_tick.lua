local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = World.find("Body"); if b then b:destroy() end
end
return M
