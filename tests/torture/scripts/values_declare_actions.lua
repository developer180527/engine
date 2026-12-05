local M = {}
function M:onStart()
  self.n = 0
  for i = 1, 100000 do eng.declareIntentAction("a"..i) end
  try("empty", eng.declareIntentAction, "")
  try("intent", eng.getIntent, self.entity)
  try("state", eng.getActionState, "a99999")
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
