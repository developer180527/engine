local M = {}
function M:onUpdate() while true do coroutine.wrap(function() pcall(function() while true do end end) end)() end end
return M
