local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 20000 do eng.createEntity("e"..self.n.."_"..i) end
end
return M
