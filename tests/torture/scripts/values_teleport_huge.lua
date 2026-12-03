local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = World.find('Body'); if b then try('huge', b.teleport, b, 1e38, 1e300, -math.huge) end
end
return M
