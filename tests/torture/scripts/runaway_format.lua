local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 50 do string.format("%99.99f", 1e308) end; string.format("%1000d", 1)
end
return M
