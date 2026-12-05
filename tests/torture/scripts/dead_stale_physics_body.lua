local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.b = eng.findEntity("Body"); eng.destroyEntity(self.b) end
  if self.n > 6 and self.b then eng.setVelocity(self.b, {x = 1, y = 1, z = 1}); eng.teleport(self.b, {x = 0, y = 5, z = 0}) end
end
return M
