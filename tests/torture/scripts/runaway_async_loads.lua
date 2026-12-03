local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do Assets.loadMeshAsync("m"..self.n.."_"..i); Assets.loadTextureAsync("t"..i); Scene.preload("s"..self.n.."_"..i) end
end
return M
