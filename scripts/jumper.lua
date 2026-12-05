-- Jump (the "Jump" action, Space by default), but only when grounded: a ray
-- down finds a surface. Attach to a dynamic-RigidBody entity above a floor.
local M = {}

function M:onUpdate(dt)
    local jump = eng.getActionState("Jump")
    if jump and jump.pressed then
        local t = eng.getComponent(self.entity, "core.Transform")
        local hit = eng.raycast{ origin = t.position, direction = { x = 0, y = -1, z = 0 }, max_distance = 1.2 }
        if hit.hit then
            eng.applyImpulse(self.entity, { x = 0, y = 6, z = 0 })
            eng.log(eng.LOG_INFO, "jumper", string.format("jump — ground %.2fm below", hit.distance))
        else
            eng.log(eng.LOG_INFO, "jumper", "airborne, no jump")
        end
    end
end

return M
