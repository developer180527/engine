local M = {}
function M:onStart()
  self.n = 0
  for _, n in ipairs({"io","os","package","debug","require","load","loadfile","dofile","loadstring","collectgarbage","ffi","jit"}) do eng.log(eng.LOG_INFO, "Script", "BAD global "..n.." = "..tostring(_G[n])) end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
