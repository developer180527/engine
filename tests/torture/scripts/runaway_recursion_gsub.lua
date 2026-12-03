local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local function f(s) return (s:gsub(".", f)) end; f("aaaa")
end
return M
