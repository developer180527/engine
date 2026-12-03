local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do Audio.play("nope"..i..".wav"); Audio.playAt("x", 0/0, math.huge, 0) end
end
return M
