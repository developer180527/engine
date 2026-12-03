local M = {}
function M:onStart() KEEP = setmetatable({}, {__gc = function() Log.info("BAD gc"); Time.frame(); Assets.meshCount(); Audio.play("x"); Physics.raycast({}, {y=-1}) end}) end
return M
