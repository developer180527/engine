local M = {}
function M:onUpdate(dt)
  local b = eng.findEntity('Body')
  if b ~= 0 then try('huge', eng.applyImpulse, b, {x = 3e38, y = -3e38, z = 3e38}) end
end
return M
