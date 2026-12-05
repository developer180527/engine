local M = {}
function M:onStart()
  self.n = 0
  for _, v in ipairs({1, "x", true, {}, function() end, 1.5}) do
    try("getComponent", eng.getComponent, v, "core.Transform")
    try("getComponent2", eng.getComponent, self.entity, v)
    try("destroyEntity", eng.destroyEntity, v)
    try("setComponent", eng.setComponent, self.entity, "core.Transform", v)
    try("setEntityParent", eng.setEntityParent, self.entity, v)
    try("setVelocity", eng.setVelocity, self.entity, v)
    try("raycast", eng.raycast, v)
    try("findEntity", eng.findEntity, v)
    try("createEntity", eng.createEntity, v)
    try("getActionState", eng.getActionState, v)
    try("loadMesh", eng.loadMesh, v)
    try("unloadMesh", eng.unloadMesh, v)
    try("unloadScene", eng.unloadScene, v)
    try("createQuery", eng.createQuery, v)
    try("registerComponent", eng.registerComponent, v)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
