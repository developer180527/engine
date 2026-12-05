local M = {}
function M:onStart()
  for _, p in ipairs{"/dev/stdin", "a/../../dev/stdin", "..", "..\\x", "C:/x", "\\\\host\\x", "CON:"} do
    try(p, eng.loadTexture, p); try(p, eng.loadScene, p); try(p, eng.playSound, p)
  end
end
return M
