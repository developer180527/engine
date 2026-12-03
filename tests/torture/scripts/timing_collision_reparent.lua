--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); self.entity:setParent(other) end
return M
