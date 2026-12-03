local M = {}
function M:onStart()
  self.n = 0
  for _, i in ipairs({-1, 8, 64, 1000, 100000, -100000, 2147483647, -2147483648, 4294967296, math.maxinteger, math.mininteger}) do try("mouse "..i, Input.mouseDown, i) end
  for _, s in ipairs({"", "\0", ("k"):rep(1000000), "\xff", "%s%s%n"}) do try("key", Input.keyDown, s); try("axis", Input.axis, s) end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
