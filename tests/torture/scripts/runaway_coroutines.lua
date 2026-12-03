local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  self.k = self.k or {}; for i = 1, 100000 do self.k[#self.k+1] = coroutine.create(function() coroutine.yield() end); coroutine.resume(self.k[#self.k]) end
end
return M
