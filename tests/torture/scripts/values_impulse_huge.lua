local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = eng.findEntity('Body'); if b ~= 0 then try('huge', eng.applyImpulse, b, {x = 1e38, y = 1e300, z = -math.huge}) end
end
return M
