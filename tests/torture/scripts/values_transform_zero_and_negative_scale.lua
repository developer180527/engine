local M = {}
function M:onStart()
  self.n = 0
  local b = eng.findEntity('Body')
  try('zero', eng.setComponent, b, 'core.Transform', {scale={x=0,y=0,z=0}})
  try('neg', eng.setComponent, b, 'core.Transform', {scale={x=-1,y=-1e30,z=1}, rotation={x=0,y=0,z=0,w=0}})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
