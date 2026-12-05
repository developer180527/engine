local M = {}
function M:onDestroy() eng.destroyEntity(self.entity); local e = eng.createEntity("late"); eng.destroyEntity(e); eng.setComponent(e, "core.Transform", {}) end
return M
