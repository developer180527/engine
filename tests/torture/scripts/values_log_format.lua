local M = {}
function M:onStart()
  self.n = 0
  eng.log(eng.LOG_INFO, "Script", "%s%s%s%n%n%n"); eng.log(eng.LOG_ERROR, "Script", ("x"):rep(5000000)); eng.log(eng.LOG_WARN, "Script", "a\0b\27[31m\n\n"); eng.log(eng.LOG_INFO, "%s%n", "\xff\xfe"); try("level", eng.log, 99, "Script", "x"); try("level", eng.log, -1, "", "")
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
