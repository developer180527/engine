local M = {}
function M:onUpdate() local s = ("a"):rep(8e6); local p = ("a"):rep(4e6) .. "b"; s:find(p, 1, true) end
return M
