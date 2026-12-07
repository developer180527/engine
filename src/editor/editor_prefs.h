#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include "editor/fly_camera.h"   // EditorCamera, GUI-free
#include "core/logger.h"
#include "core/json_read.h"

// Lightweight editor state persistence.
// Saves/loads camera position, last selected entity name and the scenes
// opened most recently. A save rewrites only its own keys, so each part
// keeps the others'.
struct EditorPrefs {
    static constexpr size_t kRecentScenes = 8;

    static void save(const std::filesystem::path& projectRoot,
                     const EditorCamera& cam,
                     const std::string&  selectedName) {
        nlohmann::json j = read(projectRoot);
        j["camera"]["position"] = {cam.position.x, cam.position.y, cam.position.z};
        j["camera"]["yaw"]      = cam.yaw;
        j["camera"]["pitch"]    = cam.pitch;
        j["selectedEntity"]     = selectedName;

        std::ofstream f(projectRoot / "editor.json");
        f << j.dump(2);
    }

    static void load(const std::filesystem::path& projectRoot,
                     EditorCamera& cam,
                     std::string&  outSelectedName) {
        auto p = projectRoot / "editor.json";
        if (!std::filesystem::exists(p)) return;
        try {
            nlohmann::json j = nlohmann::json::parse(std::ifstream(p));
            // Every read is bounds- and type-checked, and the try/catch above
            // is NOT what makes that safe: a short `position` array is
            // undefined behaviour, not an exception, so the handler never saw
            // it. `{"camera":{"position":[]}}` segfaulted here — on the
            // project-OPEN path, meaning a corrupt editor.json made the project
            // impossible to open. See core/json_read.h.
            if (j.is_object() && j.contains("camera")) {
                const auto& jc = j["camera"];
                jsonread::readFloats(jc, "position", &cam.position.x, 3);
                cam.yaw   = jsonread::readFloat(jc, "yaw",   cam.yaw);
                cam.pitch = jsonread::readFloat(jc, "pitch", cam.pitch);
            }
            if (j.is_object() && j.contains("selectedEntity")
                && j["selectedEntity"].is_string())
                outSelectedName = j["selectedEntity"].get<std::string>();
        } catch (...) {}
    }

    // The scenes opened most recently, newest first, relative to the project.
    static std::vector<std::string> recentScenes(const std::filesystem::path& projectRoot) {
        std::vector<std::string> out;
        const nlohmann::json j = read(projectRoot);
        if (const auto it = j.find("recentScenes"); it != j.end() && it->is_array())
            for (const auto& e : *it)
                if (e.is_string() && out.size() < kRecentScenes) out.push_back(e.get<std::string>());
        return out;
    }
    // `rel` opened: first in the list, once.
    static void touchScene(const std::filesystem::path& projectRoot, const std::string& rel) {
        std::vector<std::string> list = recentScenes(projectRoot);
        list.erase(std::remove(list.begin(), list.end(), rel), list.end());
        list.insert(list.begin(), rel);
        if (list.size() > kRecentScenes) list.resize(kRecentScenes);
        nlohmann::json j = read(projectRoot);
        j["recentScenes"] = list;
        std::ofstream(projectRoot / "editor.json") << j.dump(2);
    }

private:
    // The file as an object; anything else (missing, damaged) is an empty one.
    static nlohmann::json read(const std::filesystem::path& projectRoot) {
        std::ifstream in(projectRoot / "editor.json");
        if (!in) return nlohmann::json::object();
        try {
            nlohmann::json j = jsonread::parseBounded(in);
            if (j.is_object()) return j;
        } catch (...) {}
        return nlohmann::json::object();
    }
};
