local M = {}
function M:onStart()
  self.n = 0
  local b = World.find('Body'); local n = math.huge
  try('inf', b.setTransform, b, {position={x=n,y=-n,z=n}, scale={x=n,y=n,z=n}})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
