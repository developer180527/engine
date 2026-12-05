local M = {}
function M:onUpdate(dt)
    local jump = eng.getActionState("Jump")
    if jump and jump.held then eng.setVelocity(self.entity, { x = 0, y = 6, z = 0 }) end
end
function M:onCollisionEnter(other)
    eng.log(eng.LOG_INFO, "test", "hit: " .. (eng.getEntityName(other) or "?"))
end
return M
