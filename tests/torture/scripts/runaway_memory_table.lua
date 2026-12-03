local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local t = {}; while true do t[#t+1] = {1,2,3,4} end
end
return M
