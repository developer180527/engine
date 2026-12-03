local M = {}
function M:onStart()
  self.n = 0
  local mt = getmetatable(self.entity); local ok, f = pcall(setmetatable, {}, mt); if ok then try("fake", mt.getTransform, f); try("fake2", mt.destroy, f) end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
