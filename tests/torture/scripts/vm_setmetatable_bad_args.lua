local M = {}
function M:onStart() try("none", setmetatable); try("one", setmetatable, {}); try("number", setmetatable, {}, 4); try("gc", setmetatable, {}, {__gc = true}) end
return M
