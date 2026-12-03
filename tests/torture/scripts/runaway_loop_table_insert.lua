local M = {}
function M:onUpdate() local a = {}; local t = setmetatable({}, {__len = function() return 1e15 end}); table.insert(t, 1, 5) end
return M
