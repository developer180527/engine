local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then for _, n in ipairs({"Body","Floor","[autorun] witness","[autorun] bad"}) do local e = eng.findEntity(n); if e ~= 0 then try("kill "..n, eng.destroyEntity, e) end end end
end
return M
