--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); other:destroy() end
return M
