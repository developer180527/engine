local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = eng.findEntity('Body'); if b ~= 0 then try('huge', eng.moveCharacter, b, 1e38, 1e300) end
end
return M
