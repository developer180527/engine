local M = {}
function M:onStart()
  self.n = 0
  local d = string.dump(function() return 1 end); Log.info("BAD dump "..#d); try("load", load, d)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
