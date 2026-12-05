--@body
-- Loads queued from every place a script runs: start, update, collisions,
-- destroy, coroutines and error handlers, with full collections in between.
local M = {}
local function flood(tag, n) for i = 1, n do Assets.loadMeshAsync(tag .. i .. ".mesh"); Assets.loadTextureAsync(tag .. ".tex") end end
function M:onStart() flood("start", 2000) end
function M:onUpdate(dt)
  flood("update", 500)
  local co = coroutine.wrap(function() for i = 1, 50 do flood("co", 10); coroutine.yield() end end)
  for i = 1, 50 do co() end
  xpcall(function() error("x") end, function() flood("handler", 100); return "h" end)
  try("finalizer", setmetatable, {}, {__gc = function() flood("gc", 50) end})
  if math.random() < 0.3 then collectgarbage("collect") end
end
function M:onCollisionEnter(o) flood("hit", 1000) end
function M:onCollisionStay(o) flood("stay", 100) end
function M:onDestroy() flood("destroy", 5000) end
return M
