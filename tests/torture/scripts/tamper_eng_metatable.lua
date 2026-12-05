local M = {}
function M:onStart()
  self.n = 0
  try("setmetatable(eng)", setmetatable, eng, {__index = function() error("hijacked") end, __gc = function() error("eng gc") end})
  try("rawset(eng)", rawset, eng, "createEntity", function() error("hijacked") end)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
