local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.b = World.find("Body"); self.b:destroy() end
  if self.n > 6 and self.b then self.b:setVelocity(1,1,1); self.b:teleport(0,5,0) end
end
return M
