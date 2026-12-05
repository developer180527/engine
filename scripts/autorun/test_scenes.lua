-- test_scenes.lua — the scene calls of `eng`, checked from a script.
-- Autorun: runs on Play, no entity attachment needed. Results go to the log.
--
-- Tests: load/unload, preload/isReady, failures, entity counts.
local M = {}

local passed = 0
local failed = 0
local total  = 0

local function log(msg) eng.log(eng.LOG_INFO, "test_scenes", msg) end
local function check(name, condition)
    total = total + 1
    if condition then
        passed = passed + 1
        log("[PASS] " .. name)
    else
        failed = failed + 1
        eng.log(eng.LOG_ERROR, "test_scenes", "[FAIL] " .. name)
    end
end

function M:onStart()
    log("Scene API test suite")

    local baseLoaded = eng.getLoadedSceneCount()
    check("getLoadedSceneCount gives an integer", math.type(baseLoaded) == "integer")

    local scene, why, code = eng.loadScene("nonexistent/bad_scene.cooked")
    check("loadScene of a missing file fails", scene == nil and code == eng.ERROR_NOT_FOUND)
    check("loadScene of an empty path raises", not pcall(eng.loadScene, ""))

    check("unloadScene(0) fails", eng.unloadScene(0) == nil)
    check("unloadScene(999999) fails", eng.unloadScene(999999) == nil)
    check("getSceneEntityCount(0) fails", eng.getSceneEntityCount(0) == nil)
    check("getSceneEntityCount(999999) fails", eng.getSceneEntityCount(999999) == nil)
    check("no scene loaded by the failures", eng.getLoadedSceneCount() == baseLoaded)

    check("isSceneReady of an unknown path is false", not eng.isSceneReady("nonexistent.cooked"))
    check("preloadScene of a bad path is accepted", eng.preloadScene("nonexistent_preload.cooked") == true)

    self.phase = "preload_wait"
    self.waitFrames = 0
    log("─── immediate tests done, waiting for the preload ───")
end

function M:onUpdate(dt)
    if self.phase == "preload_wait" then
        self.waitFrames = self.waitFrames + 1
        if self.waitFrames > 5 then   -- the bad preload has settled
            check("isSceneReady of a failed preload is a boolean",
                  type(eng.isSceneReady("nonexistent_preload.cooked")) == "boolean")
            self.phase = "done"
            if failed == 0 then log("ALL " .. total .. " SCENE TESTS PASSED")
            else eng.log(eng.LOG_ERROR, "test_scenes", failed .. "/" .. total .. " SCENE TESTS FAILED") end
        end
    end
end

return M
