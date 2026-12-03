local M = {}
function M:onDestroy() self.entity:destroy(); local e = World.create("late"); e:destroy(); e:setTransform({}) end
return M
