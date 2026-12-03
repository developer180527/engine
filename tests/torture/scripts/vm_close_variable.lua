local M = {}
function M:onUpdate() local x <close> = setmetatable({}, {__close = function() error("close") end}) end
return M
