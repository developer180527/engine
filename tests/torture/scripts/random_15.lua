local M = {}
local seed = 118785
local function rnd(n) seed = (seed * 1103515245 + 12345) % 2147483648; return (seed // 65536) % n + 1 end
function M:onStart() self.pool = {self.entity} end
function M:onUpdate()
  local mt = getmetatable(self.entity)
  local es, fs = {}, {}
  for k, f in pairs(mt) do if type(f) == "function" then es[#es+1] = k end end
  table.sort(es)
  for _, t in ipairs({{"World",World},{"Input",Input},{"Time",Time},{"Physics",Physics},{"Assets",Assets},{"Scene",Scene},{"Audio",Audio}}) do
    local ks = {}; for k in pairs(t[2]) do ks[#ks+1] = k end; table.sort(ks)
    for _, k in ipairs(ks) do fs[#fs+1] = t[2][k] end
  end
  local function val()
    local r = rnd(14)
    if r <= 4 then return self.pool[rnd(#self.pool)] end
    return ({0, -1, 1e38, 0/0, "Body", "n"..rnd(40), {x=0/0}, {position={x=1,y=2,z=3}}, true, math.maxinteger})[r-4]
  end
  for i = 1, 100 do
    local ok, r
    if rnd(3) == 1 then ok, r = pcall(fs[rnd(#fs)], val(), val(), val(), val())
    else ok, r = pcall(mt[es[rnd(#es)]], self.pool[rnd(#self.pool)], val(), val(), val()) end
    if ok and type(r) == "userdata" and #self.pool < 200 then self.pool[#self.pool+1] = r end
  end
end
return M
