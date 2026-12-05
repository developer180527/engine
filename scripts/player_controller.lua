-- First-person controller: the "Look" movement turns it (and pitches a child
-- "PlayerCamera"), "Move" walks relative to facing, "Jump" jumps. Attach to a
-- CharacterController entity. The actions are the project's input.json.
local M = {}
local function clamp(v, lo, hi) if v<lo then return lo elseif v>hi then return hi else return v end end

function M:onStart()
    self.speed=5.0; self.jumpSpeed=6.0; self.sens=0.0025; self.eyeHeight=1.6
    self.yaw=0.0; self.pitch=0.0
    self.camera = eng.findEntity("PlayerCamera")
end

function M:onUpdate(dt)
    local dx, dy = eng.readLookDelta()
    dx = clamp(dx or 0,-100,100); dy = clamp(dy or 0,-100,100)
    self.yaw   = self.yaw   - dx * self.sens
    self.pitch = clamp(self.pitch + dy * self.sens, -1.4, 1.4)

    -- body yaw (camera child inherits it)
    local hy = self.yaw*0.5
    eng.setComponent(self.entity, "core.Transform", { rotation = { x=0, y=math.sin(hy), z=0, w=math.cos(hy) } })

    -- child camera: local head offset + pitch
    if self.camera ~= 0 and eng.isEntityAlive(self.camera) then
        local hp = self.pitch*0.5
        eng.setComponent(self.camera, "core.Transform", {
            position = { x=0, y=self.eyeHeight, z=0 },
            rotation = { x=math.sin(hp), y=0, z=0, w=math.cos(hp) } })
    end

    -- move relative to facing
    local move = eng.getActionState("Move") or { x = 0, y = 0 }
    local fwd, strafe = move.y, -move.x
    local fx,fz = -math.sin(self.yaw), -math.cos(self.yaw)
    local rx,rz =  math.cos(self.yaw), -math.sin(self.yaw)
    eng.moveCharacter(self.entity, (fx*fwd+rx*strafe)*self.speed, (fz*fwd+rz*strafe)*self.speed)

    local jump = eng.getActionState("Jump")
    local state = eng.getComponent(self.entity, "core.CharacterState")
    if jump and jump.pressed and state and state.grounded ~= 0 then
        eng.jumpCharacter(self.entity, self.jumpSpeed)
    end
end
return M
