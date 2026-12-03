local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local s = ("a"):rep(40); s:find(("a*"):rep(30).."b")
end
return M
