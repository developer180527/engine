--@body
local M = {}
function M:onCollisionEnter(other) Log.info("BAD collision"); for i = 1, 100 do World.create("s"..i) end end
return M
