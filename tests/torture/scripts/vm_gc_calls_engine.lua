local M = {}
function M:onStart() KEEP = setmetatable({}, {__gc = function() local e = eng.createEntity("from gc"); if e then eng.destroyEntity(e) end; eng.findEntity("Body") end}) end
return M
