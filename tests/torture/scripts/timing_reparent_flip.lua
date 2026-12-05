local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local function get(n) local e = eng.findEntity(n); if e == 0 then e = eng.createEntity(n) end; return e end
  local a, b = get("fa"), get("fb")
  if self.n % 2 == 0 then eng.setEntityParent(a, 0); eng.setEntityParent(b, a) else eng.setEntityParent(b, 0); eng.setEntityParent(a, b) end
end
return M
