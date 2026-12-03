local M = {}
function M:onStart()
  self.n = 0
  getmetatable(self.entity).__gc = function() error("entity gc") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
