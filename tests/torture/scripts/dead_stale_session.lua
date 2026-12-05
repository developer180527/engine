-- A handle kept in a global for the next Play: each Play has a Lua state of
-- its own, so KEEP starts empty again; if it did not, every call is tried.
KEEP = KEEP or {}
local M = {}
function M:onStart()
  if KEEP.e then for name, f in pairs(eng) do if type(f) == "function" then try("stale:"..name, f, KEEP.e, 1, 1, 1) end end end
  KEEP.e = eng.createEntity("old")
end
return M
