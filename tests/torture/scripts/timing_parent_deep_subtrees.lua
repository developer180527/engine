local M = {}
local function chain(n) local top = World.create(n); local p = top; for i = 1, 100 do local q = World.create(n..i); q:setParent(p); p = q end return top, p end
function M:onStart()
  local a, aend = chain("a"); local b = chain("b")
  b:setParent(aend)
end
return M
