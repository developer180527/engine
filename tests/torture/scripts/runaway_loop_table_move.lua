local M = {}
function M:onUpdate() local t = setmetatable({}, {__index = function() return 1 end, __newindex = function() end}); table.move(t, 1, 1e15, 2, t) end
return M
