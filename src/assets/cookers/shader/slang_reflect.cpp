#include "assets/cookers/shader/slang_reflect.h"

#include <nlohmann/json.hpp>

namespace shadercook {

bool readSlangBindings(const std::string& text, std::vector<assetlib::ShaderBinding>& out,
                       std::string& error) {
    out.clear();
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        error = std::string("Slang's reflection is not JSON: ") + e.what();
        return false;
    }
    if (!j.is_object() || !j.contains("parameters") || !j["parameters"].is_array()) {
        error = "Slang's reflection has no \"parameters\" list";
        return false;
    }
    for (const auto& p : j["parameters"]) {
        assetlib::ShaderBinding b;
        b.name = p.value("name", std::string{});
        if (b.name.empty()) { error = "a reflected parameter has no name"; return false; }
        const auto& bind = p.value("binding", nlohmann::json::object());
        // A descriptor slot is a WGSL @binding; its space, the @group. A
        // parameter held in a uniform buffer instead ("uniform" kind) is kept
        // as "other" so the renderer refuses it by name.
        if (bind.value("kind", std::string{}) == "descriptorTableSlot") {
            b.binding = bind.value("index", 0u);
            b.group   = bind.value("space", 0u);
        }
        const auto& type = p.value("type", nlohmann::json::object());
        const std::string kind = type.value("kind", std::string{});
        if (kind == "resource" && type.value("baseShape", std::string{}) == "texture2D")
            b.kind = assetlib::kBindTexture2D;
        else if (kind == "samplerState")
            b.kind = assetlib::kBindSampler;
        else
            b.kind = assetlib::kBindOther;
        out.push_back(std::move(b));
    }
    return true;
}

} // namespace shadercook
