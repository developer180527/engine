--@body
local M = {}
function M:onCollisionEnter(other) eng.log(eng.LOG_INFO, "Script", "BAD collision"); for i = 1, 100 do eng.createEntity("s"..i) end end
return M
