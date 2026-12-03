local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local t = {}; t[1] = "x"; table.concat(t, ("y"):rep(1000), 1, math.maxinteger)
end
return M
