local M = {}
function M:onStart()
  self.n = 0
  local f = eng.findEntity("flecs"); if f ~= 0 then try("child of flecs", eng.setEntityParent, self.entity, f); try("flecs child", eng.setEntityParent, f, self.entity); try("destroy flecs", eng.destroyEntity, f) else eng.log(eng.LOG_INFO, "Script", "BAD flecs not found") end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
