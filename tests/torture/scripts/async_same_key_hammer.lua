-- One path requested, polled, unloaded and requested again, thousands of times a
-- tick: the loader's in-flight and waiter maps under one key.
local M = {}
function M:onUpdate(dt)
  for i = 1, 4000 do
    Assets.loadMeshAsync("same.mesh"); Assets.loadTextureAsync("same.tex")
    try("query", Assets.queryMesh, "same.mesh"); try("loading", Assets.isLoading, "same.mesh")
    if i % 7 == 0 then try("unload", Assets.unloadMesh, Assets.queryMesh("same.mesh")) end
  end
end
return M
