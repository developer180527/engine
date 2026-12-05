local M = {}
function M:onStart()
  self.n = 0
  local n, h = 0/0, math.huge
  try("nan", eng.raycast, {origin = {x=n,y=n,z=n}, direction = {x=n,y=n,z=n}, max_distance = n})
  try("inf", eng.raycast, {origin = {x=h,y=h,z=h}, direction = {x=h,y=-h,z=h}, max_distance = h})
  try("zero direction", eng.raycast, {origin = {}, direction = {}, max_distance = 10})
  try("negative distance", eng.raycast, {origin = {y=5}, direction = {y=-1}, max_distance = -100})
  try("huge distance", eng.raycast, {origin = {y=5}, direction = {y=-1}, max_distance = 1e300})
  try("nothing", eng.raycast, {})
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
