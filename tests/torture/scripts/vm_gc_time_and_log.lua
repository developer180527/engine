local M = {}
function M:onStart() KEEP = setmetatable({}, {__gc = function() eng.log(eng.LOG_INFO, "Script", "BAD gc"); eng.getTime(); eng.getAssetCounts(); eng.playSound("x"); eng.raycast({origin = {}, direction = {y=-1}, max_distance = 1}) end}) end
return M
