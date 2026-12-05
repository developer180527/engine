local M = {}
function M:onStart()
  self.n = 0
  eng.log = function() error("no log") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
