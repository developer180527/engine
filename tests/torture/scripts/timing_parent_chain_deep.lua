local M = {}
function M:onStart()
  self.n = 0
  local p = World.create("d0"); for i = 1, 3000 do local q = World.create("d"..i); q:setParent(p); p = q end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
