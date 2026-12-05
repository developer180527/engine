-- Scene preload, readiness, load and unload, the same and different scenes,
-- thousands at once.
local M = {}
function M:onStart() self.n = 0 end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do
    try("preload", eng.preloadScene, "storm" .. (i % 50) .. ".scene")
    try("ready", eng.isSceneReady, "storm" .. (i % 50) .. ".scene")
  end
  for i = 1, 20 do
    local h = eng.loadScene("storm" .. i .. ".scene")
    try("count", eng.getSceneEntityCount, h); try("unload", eng.unloadScene, h); try("unload twice", eng.unloadScene, h)
  end
  try("active", eng.getLoadedSceneCount)
end
return M
