-- test_assets.lua — the asset calls of `eng`, checked from a script.
-- Autorun: runs on Play, no entity attachment needed. Results go to the log.
--
-- Tests: sync load/unload, background load/query, counts, failures.
local M = {}

local passed = 0
local failed = 0
local total  = 0

local function log(msg) eng.log(eng.LOG_INFO, "test_assets", msg) end
local function check(name, condition)
    total = total + 1
    if condition then
        passed = passed + 1
        log("[PASS] " .. name)
    else
        failed = failed + 1
        eng.log(eng.LOG_ERROR, "test_assets", "[FAIL] " .. name)
    end
end

-- ── Phase 1: loaded now ────────────────────────────────────────────────
function M:onStart()
    log("Asset API test suite")

    local counts = eng.getAssetCounts()
    check("getAssetCounts gives counts", counts and math.type(counts.meshes) == "integer"
          and math.type(counts.textures) == "integer" and math.type(counts.materials) == "integer")
    log("Baseline: meshes=" .. counts.meshes .. " textures=" .. counts.textures .. " materials=" .. counts.materials)

    -- A path that is not there: nil, the reason, the code
    local mesh, why, code = eng.loadMesh("nonexistent/garbage.cooked")
    check("loadMesh of a missing file fails", mesh == nil and code == eng.ERROR_NOT_FOUND)
    check("loadTexture of a missing file fails", eng.loadTexture("nonexistent/garbage.cooked") == nil)
    check("loadMesh of an empty path raises", not pcall(eng.loadMesh, ""))

    -- Unloading what is not loaded fails
    check("unloadMesh(0) fails", eng.unloadMesh(0) == nil)
    check("unloadMesh(999999) fails", eng.unloadMesh(999999) == nil)
    check("unloadTexture(0) fails", eng.unloadTexture(0) == nil)
    check("unloadMaterial(0) fails", eng.unloadMaterial(0) == nil)

    -- Nothing requested: not loaded, not loading
    check("getLoadedMesh of an unknown path is 0", eng.getLoadedMesh("nonexistent.cooked") == 0)
    check("getLoadedTexture of an unknown path is 0", eng.getLoadedTexture("nonexistent.cooked") == 0)
    check("isAssetLoading of an unknown path is false", not eng.isAssetLoading("nonexistent.cooked"))

    self.phase = "sync_done"
    log("─── loaded-now tests done ───")
end

-- ── Phase 2: loaded in the background (polled each frame) ──────────────
function M:onUpdate(dt)
    if self.phase == "sync_done" then
        check("requestMesh of a bad path is accepted", eng.requestMesh("nonexistent_async.cooked") == true)
        check("isAssetLoading gives a boolean", type(eng.isAssetLoading("nonexistent_async.cooked")) == "boolean")
        self.phase = "async_wait"
        self.asyncFrames = 0
    elseif self.phase == "async_wait" then
        self.asyncFrames = self.asyncFrames + 1
        if self.asyncFrames > 5 then   -- the bad path has failed by now
            check("getLoadedMesh of a failed request is 0", eng.getLoadedMesh("nonexistent_async.cooked") == 0)
            self.phase = "done"
            if failed == 0 then log("ALL " .. total .. " ASSET TESTS PASSED")
            else eng.log(eng.LOG_ERROR, "test_assets", failed .. "/" .. total .. " ASSET TESTS FAILED") end
        end
    end
end

return M
