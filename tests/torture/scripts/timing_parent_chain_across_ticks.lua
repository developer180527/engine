local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  self.p = self.p or World.create("root"); for i = 1, 20 do local q = World.create("t"..self.n.."_"..i); q:setParent(self.p); self.p = q end
end
return M
