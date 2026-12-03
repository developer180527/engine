local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  while true do pcall(function() while true do end end) end
end
return M
