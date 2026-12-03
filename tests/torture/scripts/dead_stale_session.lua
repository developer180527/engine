KEEP = KEEP or {}
local M = {}
function M:onStart()
  if KEEP.e then for name, f in pairs(getmetatable(KEEP.e)) do if type(f) == "function" then try("stale:"..name, f, KEEP.e, 1, 1, 1) end end end
  KEEP.e = World.create("old")
end
return M
