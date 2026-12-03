local M = {}
function M:onStart()
  self.n = 0
  math.random = nil; math.floor = nil; string.format = nil; table.insert = nil; pairs = nil; pcall = nil; type = nil; error = nil
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
