local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = World.find('Body'); if b then local n = 0/0; try('nan', b.applyImpulse, b, n, n, n) end
end
return M
