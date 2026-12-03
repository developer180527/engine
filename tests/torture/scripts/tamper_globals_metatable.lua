local M = {}
function M:onStart()
  self.n = 0
  setmetatable(_G, {__index = function(t, k) error("global "..k) end, __newindex = function() error("no") end})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
