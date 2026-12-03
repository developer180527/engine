local M = {}
function M:onStart()
  self.n = 0
  getmetatable("").__index = nil
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
