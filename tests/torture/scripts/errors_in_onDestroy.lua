local M = {}
function M:onDestroy() error("going down") end
return M
