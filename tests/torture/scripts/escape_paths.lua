local M = {}
function M:onStart()
  self.n = 0
  for _, p in ipairs({"/etc/passwd", "../../../../../../../../etc/passwd", "file:///etc/passwd", "C:\\Windows\\win.ini", "\\\\server\\share", "/dev/zero", "/dev/random", "/dev/stdin", "", ".", "..", "a\0b", ("x"):rep(100000)}) do
    try("mesh "..p:sub(1,20), eng.loadMesh, p); try("texture", eng.loadTexture, p); try("async", eng.requestMesh, p); try("asyncTex", eng.requestTexture, p)
    try("query", eng.getLoadedMesh, p); try("scene", eng.loadScene, p); try("preload", eng.preloadScene, p); try("audio", eng.playSound, p)
    try("anim", eng.playAnimation, self.entity, p, 0)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
