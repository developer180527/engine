local M = {}
function M:onStart()
  self.n = 0
  Log.info("%s%s%s%n%n%n"); Log.error(("x"):rep(5000000)); Log.warn("a\0b\27[31m\n\n"); Log.info("\xff\xfe")
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
