--@body
local M = {}
function M:onCollisionEnter(other) eng.log(eng.LOG_INFO, "Script", "BAD collision"); eng.destroyEntity(other); eng.destroyEntity(self.entity) end
return M
