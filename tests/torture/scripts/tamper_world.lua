local M = {}
function M:onStart()
  self.n = 0
  for k in pairs(World) do World[k] = nil end; Time = 5; Physics = "x"; Input = setmetatable({}, {__index = function() error("gone") end})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
