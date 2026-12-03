--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); other:teleport(0,50,0); self.entity:teleport(0,50,0) end
return M
