--@body
local M = {}
function M:onCollisionEnter(other) eng.log(eng.LOG_INFO, "Script", "BAD collision"); eng.teleport(other, {x = 0, y = 50, z = 0}); eng.teleport(self.entity, {x = 0, y = 50, z = 0}) end
return M
