local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  self.p = self.p or eng.createEntity("root"); for i = 1, 20 do local q = eng.createEntity("t"..self.n.."_"..i); eng.setEntityParent(q, self.p); self.p = q end
end
return M
