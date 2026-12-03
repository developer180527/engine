local M = {}
function M:onUpdate() for i = 1, 1000 do setmetatable({}, {__gc = function() while true do end end}) end; local t = {}; for i = 1, 1e6 do t[i] = {} end end
return M
