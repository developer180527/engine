local M = {}
function M:onStart()
  self.n = 0
  getmetatable(self.entity).__index = function() while false do end; error("hijacked") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
