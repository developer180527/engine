local M = {}
function M:onStart()
  self.n = 0
  local a, b = World.create("ca"), World.create("cb"); try("a->b", a.setParent, a, b); try("b->a", b.setParent, b, a)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
