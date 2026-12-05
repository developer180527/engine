local M = {}
function M:onStart()
  self.n = 0
  for name, f in pairs(eng) do
    if type(f) == "function" then try("eng."..name.."()", f) end
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
