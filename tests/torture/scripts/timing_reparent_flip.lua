local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local a, b = World.find("fa") or World.create("fa"), World.find("fb") or World.create("fb")
  if self.n % 2 == 0 then a:clearParent(); b:setParent(a) else b:clearParent(); a:setParent(b) end
end
return M
