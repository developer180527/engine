local M = {}
function M:onStart()
  self.n = 0
  for _, p in ipairs({"/etc/passwd", "../../../../../../../../etc/passwd", "file:///etc/passwd", "C:\\Windows\\win.ini", "\\\\server\\share", "/dev/zero", "/dev/random", "/dev/stdin", "", ".", "..", "a\0b", ("x"):rep(100000)}) do
    try("mesh "..p:sub(1,20), Assets.loadMesh, p); try("texture", Assets.loadTexture, p); try("async", Assets.loadMeshAsync, p); try("asyncTex", Assets.loadTextureAsync, p)
    try("query", Assets.queryMesh, p); try("scene", Scene.load, p); try("preload", Scene.preload, p); try("audio", Audio.play, p)
  end
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
