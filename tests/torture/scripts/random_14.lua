local M = {}
local seed = 110866
local function rnd(n) seed = (seed * 1103515245 + 12345) % 2147483648; return (seed // 65536) % n + 1 end
function M:onStart() self.pool = {self.entity} end
function M:onUpdate()
  local fs = {}
  local ks = {}; for k, f in pairs(eng) do if type(f) == "function" then ks[#ks+1] = k end end
  table.sort(ks)
  for _, k in ipairs(ks) do fs[#fs+1] = eng[k] end
  local function val()
    local r = rnd(16)
    if r <= 5 then return self.pool[rnd(#self.pool)] end
    return ({0, -1, 1e38, 0/0, "Body", "core.Transform", "n"..rnd(40), {x=0/0}, {position={x=1,y=2,z=3}}, true, math.maxinteger})[r-5]
  end
  for i = 1, 100 do
    local ok, r = pcall(fs[rnd(#fs)], val(), val(), val(), val())
    if ok and math.type(r) == "integer" and r ~= 0 and #self.pool < 200 then self.pool[#self.pool+1] = r end
  end
end
return M
