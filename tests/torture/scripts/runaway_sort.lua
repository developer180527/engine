local M = {}
function M:onStart()
  self.n = 0
  local t = {}; for i = 1, 5000 do t[i] = i % 7 end; table.sort(t, function() return true end)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
