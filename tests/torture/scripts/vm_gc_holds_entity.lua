local M = {}
function M:onStart() local e = self.entity; KEEP = setmetatable({}, {__gc = function() e:name(); e:destroy() end}) end
return M
