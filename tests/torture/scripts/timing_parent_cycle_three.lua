local M = {}
function M:onStart()
  self.n = 0
  local a, b, d = World.create("ca"), World.create("cb"), World.create("cc"); a:setParent(b); b:setParent(d); d:setParent(a)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
