--@body
local M = {}
function M:onCollisionEnter(o) try("load", eng.loadScene, "nope.scene"); try("preload", eng.preloadScene, "../../etc/passwd") end
return M
