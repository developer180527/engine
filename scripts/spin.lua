-- spin.lua — rotates the owning entity around the Y axis.
-- Demonstrates: instance state (self.t), the entity (self.entity, an
-- integer), a component as a table, eng.log.
local M = {}

function M:onStart()
    self.t = 0
    eng.log(eng.LOG_INFO, "spin", "started on '" .. eng.getEntityName(self.entity) .. "'")
end

function M:onUpdate(dt)
    self.t = self.t + dt
    local a = self.t                  -- angle in radians (accumulates)
    eng.setComponent(self.entity, "core.Transform", {
        rotation = { x = 0, y = math.sin(a * 0.5), z = 0, w = math.cos(a * 0.5) } })
end

function M:onDestroy()
    eng.log(eng.LOG_INFO, "spin", "stopped")
end

return M
