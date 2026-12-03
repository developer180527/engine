local M = {}
function M:onStart()
  for _, p in ipairs{"/dev/stdin", "a/../../dev/stdin", "..", "..\\x", "C:/x", "\\\\host\\x", "CON:"} do
    try(p, Assets.loadTexture, p); try(p, Scene.load, p); try(p, Audio.play, p)
  end
end
return M
