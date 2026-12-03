local M = {}
function M:onStart()
  self.n = 0
  for tn, t in pairs({World=World, Input=Input, Log=Log, Time=Time, Audio=Audio, Physics=Physics, Assets=Assets, Scene=Scene}) do
    for name, f in pairs(t) do try(tn.."."..name.."()", f) end
  end
  for name, f in pairs(getmetatable(self.entity)) do
    if type(f) == "function" then try("entity."..name.."()", f) end
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
