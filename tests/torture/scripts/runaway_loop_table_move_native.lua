local M = {}
function M:onUpdate() local a = {}; local t = setmetatable({}, {__index = a, __newindex = a}); table.move(t, 1, 1e15, 2, t) end
return M
