local M = {}
function M:onStart()
  self.n = 0
  for i = 1, 100000 do Input.declareAction("a"..i) end
  try("empty", Input.declareAction, "")
  try("down", self.entity.intentDown, self.entity, "a99999")
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
