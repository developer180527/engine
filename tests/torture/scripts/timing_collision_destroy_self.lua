--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); self.entity:destroy() end
return M
