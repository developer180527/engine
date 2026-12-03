local M = {}
function M:onStart()
  self.n = 0
  local b = World.find('Body'); local n = 0/0
  try('nan', b.setTransform, b, {position={x=n,y=n,z=n}, rotation={x=n,y=n,z=n,w=n}, scale={x=n,y=n,z=n}})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
