--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); error("in collision") end
return M
