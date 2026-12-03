local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local t = setmetatable({}, {}); getmetatable(t).__index = function(a, k) return a[k.."x"] end; local _ = t.a
end
return M
