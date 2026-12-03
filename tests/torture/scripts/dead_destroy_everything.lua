local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then for _, n in ipairs({"Body","Floor","[autorun] witness","[autorun] bad"}) do local e = World.find(n); if e then try("kill "..n, e.destroy, e) end end end
end
return M
