local M = {}
function M:onStart()
  self.n = 0
  local f = World.find("flecs"); if f then try("child of flecs", self.entity.setParent, self.entity, f); try("flecs child", f.setParent, f, self.entity); try("destroy flecs", f.destroy, f) else Log.info("BAD flecs not found") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
