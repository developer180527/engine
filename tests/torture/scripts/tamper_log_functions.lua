local M = {}
function M:onStart()
  self.n = 0
  Log.info = function() error("no log") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
