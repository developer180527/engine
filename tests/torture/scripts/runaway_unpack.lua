local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  table.unpack({}, 1, 1e8)
end
return M
