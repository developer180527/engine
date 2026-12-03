local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  error("boom")
end
return M
