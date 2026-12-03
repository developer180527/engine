local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local s = ("x"):rep(math.maxinteger // 2)
end
return M
