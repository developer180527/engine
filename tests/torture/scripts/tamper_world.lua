local M = {}
function M:onStart()
  self.n = 0
  for k in pairs(eng) do eng[k] = nil end; eng = 5; ENG = setmetatable({}, {__index = function() error("gone") end})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
