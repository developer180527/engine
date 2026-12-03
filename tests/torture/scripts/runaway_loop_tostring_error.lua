local M = {}
function M:onUpdate() error(setmetatable({}, {__tostring = function() while true do end end})) end
return M
