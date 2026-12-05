local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do eng.requestMesh("m"..self.n.."_"..i); eng.requestTexture("t"..i); eng.preloadScene("s"..self.n.."_"..i) end
end
return M
