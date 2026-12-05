local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.e = eng.createEntity('victim') end
  if self.n == 10 then eng.destroyEntity(self.e) end
  if self.n == 12 then try('applyImpulse', eng.applyImpulse, self.e, {x = 1, y = 1, z = 1}) end
end
return M
