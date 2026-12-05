local M = {}
function M:onStart()
  self.n = 0

end
function M:onUpdate(dt)
  self.n = self.n + 1
  for i = 1, 2000 do eng.playSound("nope"..i..".wav"); pcall(eng.playSoundAt, "x", {x = 0/0, y = math.huge, z = 0}) end
end
return M
