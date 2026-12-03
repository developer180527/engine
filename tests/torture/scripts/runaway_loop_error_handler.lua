local M = {}
function M:onUpdate() while true do xpcall(function() error("x") end, function() while true do end end) end end
return M
