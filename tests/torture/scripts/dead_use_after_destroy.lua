local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  if self.n == 5 then self.e = World.create("victim") end
  if self.n == 10 then self.e:destroy() end
  if self.n > 11 and self.n < 15 then
    for name, f in pairs(getmetatable(self.entity)) do
      if type(f) == "function" and name ~= "destroy" and name ~= "__index" then try("dead:"..name, f, self.e, 1, 1, 1) end
    end
    try("dead:setTransform", self.e.setTransform, self.e, {})
    try("dead:setParent", self.e.setParent, self.e, self.entity)
    try("parent to dead", self.entity.setParent, self.entity, self.e)
  end
end
return M
