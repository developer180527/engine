-- Garbage made and collected in full between thousands of loads every tick,
-- so the collector runs while the loader's jobs do. (Finalizers are refused to
-- scripts: the attempt is made once, through try.)
local M = {}
function M:onStart() try("finalizer", setmetatable, {}, {__gc = function() end}) end
function M:onUpdate(dt)
  local weak = setmetatable({}, {__mode = "v"})
  for i = 1, 20000 do
    weak[i] = {i, tostring(i), {}}
    if i % 20 == 0 then Assets.loadMeshAsync("gc" .. i .. ".mesh") end
    if i % 5000 == 0 then collectgarbage("collect") end
  end
  collectgarbage("collect")
end
return M
