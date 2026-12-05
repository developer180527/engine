local M = {}
local function chain(n) local top = eng.createEntity(n); local p = top; for i = 1, 100 do local q = eng.createEntity(n..i); eng.setEntityParent(q, p); p = q end return top, p end
function M:onStart()
  local a, aend = chain("a"); local b = chain("b")
  eng.setEntityParent(b, aend)
end
return M
