-- One path requested, polled, unloaded and requested again, thousands of times a
-- tick: the loader's in-flight and waiter maps under one key.
local M = {}
function M:onUpdate(dt)
  for i = 1, 4000 do
    eng.requestMesh("same.mesh"); eng.requestTexture("same.tex")
    try("query", eng.getLoadedMesh, "same.mesh"); try("loading", eng.isAssetLoading, "same.mesh")
    if i % 7 == 0 then try("unload", eng.unloadMesh, eng.getLoadedMesh("same.mesh")) end
  end
end
return M
