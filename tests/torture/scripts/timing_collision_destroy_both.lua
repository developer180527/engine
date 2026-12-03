--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); other:destroy(); self.entity:destroy() end
return M
