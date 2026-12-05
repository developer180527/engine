-- Floods the asset service every tick, so a backlog of thousands is still
-- queued when the session stops and the engine shuts down. (Its loads run on the
-- service's own worker thread, not the job system's I/O lane: WO-079.)
local M = {}
function M:onStart() self.n = 0 end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 5000 do Assets.loadMeshAsync("backlog/m" .. self.n .. "_" .. i .. ".mesh") end
end
return M
