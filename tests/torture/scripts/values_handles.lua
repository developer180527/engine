local M = {}
function M:onStart()
  self.n = 0
  for _, i in ipairs({-1, 0, 1, 2, 3, 99999, 2147483647, 4294967295, 4294967296, math.maxinteger, math.mininteger}) do
    try("unloadMesh", Assets.unloadMesh, i); try("unloadTexture", Assets.unloadTexture, i); try("unloadMaterial", Assets.unloadMaterial, i)
    try("sceneUnload", Scene.unload, i); try("sceneCount", Scene.entityCount, i)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
