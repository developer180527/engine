local M = {}
function M:onStart()
  self.n = 0
  for _, v in ipairs({1, "x", true, {}, function() end}) do
    try("getTransform", self.entity.getTransform, v)
    try("destroy", self.entity.destroy, v)
    try("setTransform", self.entity.setTransform, self.entity, v)
    try("setParent", self.entity.setParent, self.entity, v)
    try("setVelocity", self.entity.setVelocity, self.entity, v, v, v)
    try("raycast", Physics.raycast, v, v, v)
    try("find", World.find, v)
    try("create", World.create, v)
    try("mouseDown", Input.mouseDown, v)
    try("loadMesh", Assets.loadMesh, v)
    try("unloadMesh", Assets.unloadMesh, v)
    try("sceneUnload", Scene.unload, v)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
