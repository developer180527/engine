-- Absurd paths handed to the I/O lane: empty, enormous, deep, odd bytes,
-- directories, the escapes the path check must refuse.
local M = {}
local paths = {
  "", ".", "..", "/", "\\", "a/../../..", string.rep("a/", 5000) .. "x.mesh",
  string.rep("n", 1 << 20), "nul\0byte.mesh", "\255\254bad.mesh", "assets", "assets/",
  "con", "aux.mesh", "a:b.mesh", "*.mesh", "?.mesh", "%s%n%x.mesh", "\n\r\t.mesh",
  "/dev/zero", "/etc/passwd", "../../../../../../etc/hosts", "C:\\Windows\\win.ini",
}
function M:onUpdate(dt)
  for _, p in ipairs(paths) do
    try("mesh", Assets.loadMeshAsync, p); try("tex", Assets.loadTextureAsync, p)
    try("query", Assets.queryMesh, p); try("preload", Scene.preload, p); try("ready", Scene.isReady, p)
  end
  try("number", Assets.loadMeshAsync, 12345); try("table", Assets.loadMeshAsync, {})
  try("nil", Assets.loadMeshAsync, nil)
end
return M
