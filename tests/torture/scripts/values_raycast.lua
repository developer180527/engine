local M = {}
function M:onStart()
  self.n = 0
  local n, h = 0/0, math.huge
  try("nan", Physics.raycast, {x=n,y=n,z=n}, {x=n,y=n,z=n}, n)
  try("inf", Physics.raycast, {x=h,y=h,z=h}, {x=h,y=-h,z=h}, h)
  try("zero direction", Physics.raycast, {}, {}, 10)
  try("negative distance", Physics.raycast, {y=5}, {y=-1}, -100)
  try("huge distance", Physics.raycast, {y=5}, {y=-1}, 1e300)
end
function M:onUpdate(dt)
  self.n = self.n + 1

end
return M
