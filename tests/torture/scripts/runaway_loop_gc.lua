local M = {}
function M:onStart() KEEP = setmetatable({}, {__gc = function() while true do end end}) end
return M
