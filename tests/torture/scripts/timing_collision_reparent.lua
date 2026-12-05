--@body
local M = {}
function M:onCollisionEnter(other) eng.log(eng.LOG_INFO, "Script", "BAD collision"); eng.setEntityParent(self.entity, other) end
return M
