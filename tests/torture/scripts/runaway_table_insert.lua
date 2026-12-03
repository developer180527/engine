local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local t = setmetatable({}, {__len = function() return math.maxinteger end}); table.insert(t, 1)
end
return M
