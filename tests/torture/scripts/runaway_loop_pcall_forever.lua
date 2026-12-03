local M = {}
local function f() while true do end end
function M:onUpdate() while true do pcall(f) end end
return M
