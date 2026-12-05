local M = {}
function M:onStart() local e = self.entity; KEEP = setmetatable({}, {__gc = function() eng.getEntityName(e); eng.destroyEntity(e) end}) end
return M
