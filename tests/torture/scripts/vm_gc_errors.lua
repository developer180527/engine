local M = {}
function M:onUpdate() setmetatable({}, {__gc = function() error("gc") end}) end
return M
