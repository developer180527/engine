--@body
local M = {}
function M:onCollisionEnter(o) try("load", Scene.load, "nope.scene"); try("preload", Scene.preload, "../../etc/passwd") end
return M
