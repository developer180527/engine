local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local co = coroutine.create(function() error("inner") end); coroutine.resume(co); coroutine.wrap(function() error("wrapped") end)()
end
return M
