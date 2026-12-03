local M = {}
function M:onStart()
  self.n = 0
  local mt = getmetatable(self.entity); for k in pairs(mt) do if k ~= "__name" then mt[k] = nil end end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
