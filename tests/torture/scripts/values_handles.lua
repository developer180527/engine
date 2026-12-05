local M = {}
function M:onStart()
  self.n = 0
  for _, i in ipairs({-1, 0, 1, 2, 3, 99999, 2147483647, 4294967295, 4294967296, math.maxinteger, math.mininteger}) do
    try("unloadMesh", eng.unloadMesh, i); try("unloadTexture", eng.unloadTexture, i); try("unloadMaterial", eng.unloadMaterial, i)
    try("sceneUnload", eng.unloadScene, i); try("sceneCount", eng.getSceneEntityCount, i)
    try("entity", eng.getComponent, i, "core.Transform"); try("query", eng.destroyQuery, i); try("blob", eng.getBlob, i)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
