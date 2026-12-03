local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local function f() return coroutine.wrap(f)() end; f()
end
return M
