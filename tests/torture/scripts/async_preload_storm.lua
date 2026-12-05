-- Scene preload, readiness, load and unload, the same and different scenes,
-- thousands at once.
local M = {}
function M:onStart() self.n = 0 end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do
    try("preload", Scene.preload, "storm" .. (i % 50) .. ".scene")
    try("ready", Scene.isReady, "storm" .. (i % 50) .. ".scene")
  end
  for i = 1, 20 do
    local h = Scene.load("storm" .. i .. ".scene")
    try("count", Scene.entityCount, h); try("unload", Scene.unload, h); try("unload twice", Scene.unload, h)
  end
  try("active", Scene.activeCount)
end
return M
