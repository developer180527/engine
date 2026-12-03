local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  error(setmetatable({}, {__tostring = function() error("again") end}))
end
return M
