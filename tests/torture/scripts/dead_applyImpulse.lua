local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.e = World.create('victim') end
  if self.n == 10 then self.e:destroy() end
  if self.n == 12 then try('applyImpulse', self.e.applyImpulse, self.e, 1, 1, 1) end
end
return M
