local M = {}
function M:onStart()
  self.n = 0
  for _, s in ipairs({"", " ", ".", "::", "a.b.c", "a::b::c", "*", "$", "!", "(x)", "\0", "a\0b", "#1", "#99999999999999", "flecs", "flecs.core", "flecs.core.Component", "Transform", "ScriptComponent", ("n"):rep(100000), "\xff\xfe", "%s%n%s%n", "../x"}) do
    try("find", eng.findEntity, s)
    try("create", eng.createEntity, s)
    try("component", eng.findComponent, s)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
