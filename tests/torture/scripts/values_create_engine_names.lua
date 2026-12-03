local M = {}
function M:onStart()
  self.n = 0
  for _, s in ipairs({"flecs", "flecs.core", "flecs.core.ChildOf", "flecs.core.Component", "::flecs::core::World", "RigidBody", "Name", "Transform"}) do
    local ok, e = pcall(World.create, s)
    if ok then try("rename-destroy "..s, e.destroy, e) end
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
