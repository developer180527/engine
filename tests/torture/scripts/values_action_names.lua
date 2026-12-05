-- Action names input.json does not have, and ones that are not text.
local M = {}
function M:onStart()
  self.n = 0
  for _, s in ipairs({"", "\0", ("k"):rep(1000000), "\xff", "%s%s%n", "Jump", "Move"}) do
    try("state", eng.getActionState, s); try("declare", eng.declareIntentAction, s)
  end
  for _, v in ipairs({-1, 2147483647, math.maxinteger, {}, true}) do try("not text", eng.getActionState, v) end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
