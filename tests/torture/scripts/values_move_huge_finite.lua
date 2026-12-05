local M = {}
function M:onUpdate(dt)
  local b = eng.findEntity('Body')
  if b ~= 0 then try('huge', eng.moveCharacter, b, 3e38, -3e38) end
end
return M
