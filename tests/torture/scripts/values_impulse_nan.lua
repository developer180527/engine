local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = eng.findEntity('Body'); if b ~= 0 then local n = 0/0; try('nan', eng.applyImpulse, b, {x = n, y = n, z = n}) end
end
return M
