local M = {}
function M:onStart()
  self.n = 0
  local e = World.create("x"); e:setTransform({}); e:destroy(); e:setTransform({position={x=1,y=2,z=3}}); e:setParent(self.entity)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
