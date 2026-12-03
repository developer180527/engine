local M = {}
function M:onStart()
  self.n = 0
  for k in pairs(_G) do if k ~= "_G" then _G[k] = nil end end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
