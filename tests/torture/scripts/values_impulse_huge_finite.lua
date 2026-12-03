local M = {}
function M:onUpdate(dt)
  local b = World.find('Body')
  if b then try('huge', b.applyImpulse, b, 3e38, -3e38, 3e38) end
end
return M
