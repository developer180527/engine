local M = {}
function M:onStart() KEEP = setmetatable({}, {__gc = function() local e = World.create("from gc"); e:destroy(); World.find("Body") end}) end
return M
