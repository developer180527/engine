local M = {}
function M:onStart() setmetatable(self, {__index = function(t, k) error("self index "..k) end}) end
function M:onUpdate() end
return M
