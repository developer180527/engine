#include "assets/cookers/shader/slang_reflect.h"

#include <cctype>
#include <functional>
#include <map>

#include <assetlib/mesh_asset.h>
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

namespace {

// "@location(N) ident : type" — the location and the identifier, from one
// declaration (a struct field or a parameter). False when it is not one.
bool parseLocated(const std::string& decl, uint32_t& loc, std::string& ident) {
    const auto at = decl.find("@location(");
    if (at == std::string::npos) return false;
    size_t i = at + 10;
    if (i >= decl.size() || !std::isdigit((unsigned char)decl[i])) return false;
    loc = 0;
    while (i < decl.size() && std::isdigit((unsigned char)decl[i])) loc = loc * 10 + uint32_t(decl[i++] - '0');
    if (i >= decl.size() || decl[i] != ')') return false;
    ++i;
    while (i < decl.size() && std::isspace((unsigned char)decl[i])) ++i;
    const size_t b = i;
    while (i < decl.size() && (std::isalnum((unsigned char)decl[i]) || decl[i] == '_')) ++i;
    ident = decl.substr(b, i - b);
    return !ident.empty();
}

// Slang's WGSL names a Slang identifier `name_K`. The base name, or "".
std::string slangBase(const std::string& ident) {
    const auto u = ident.rfind('_');
    if (u == std::string::npos || u + 1 == ident.size()) return {};
    for (size_t i = u + 1; i < ident.size(); ++i)
        if (!std::isdigit((unsigned char)ident[i])) return {};
    return ident.substr(0, u);
}

// Every "@location(N) ident" a WGSL entry point takes, through its struct
// parameters' fields and its own parameters.
bool wgslEntryLocations(const std::string& wgsl, const std::string& entry,
                        std::map<std::string, uint32_t>& out, std::string& error) {
    const std::string head = "fn " + entry + "(";
    const auto f = wgsl.find(head);
    if (f == std::string::npos) { error = "the WGSL has no entry \"" + entry + "\""; return false; }
    // A parameter list holds no ')' of its own: @location(N) does, so scan by depth.
    size_t i = f + head.size();
    int depth = 0;
    std::string params;
    for (; i < wgsl.size(); ++i) {
        if (wgsl[i] == '(') ++depth;
        else if (wgsl[i] == ')') { if (depth == 0) break; --depth; }
        params += wgsl[i];
    }
    auto add = [&](const std::string& decl) {
        uint32_t loc = 0; std::string ident;
        if (parseLocated(decl, loc, ident)) out[ident] = loc;
    };
    depth = 0;
    std::string cur;
    auto param = [&](const std::string& decl) {
        if (decl.find("@location(") != std::string::npos) { add(decl); return; }
        const auto colon = decl.find(':');
        if (colon == std::string::npos) return;
        std::string type = decl.substr(colon + 1);
        type.erase(0, type.find_first_not_of(" \t\n"));
        type.erase(type.find_last_not_of(" \t\n") + 1);
        const auto s = wgsl.find("struct " + type);
        if (s == std::string::npos) return;
        const auto ob = wgsl.find('{', s), cb = wgsl.find('}', s);
        if (ob == std::string::npos || cb == std::string::npos) return;
        const std::string body = wgsl.substr(ob + 1, cb - ob - 1);
        size_t a = 0;
        while (a < body.size()) {
            const auto e = body.find(',', a);
            add(body.substr(a, e == std::string::npos ? std::string::npos : e - a));
            if (e == std::string::npos) break;
            a = e + 1;
        }
    };
    for (size_t p = 0; p < params.size(); ++p) {
        const char c = params[p];
        if (c == '(') ++depth; else if (c == ')') --depth;
        if (c == ',' && depth == 0) { param(cur); cur.clear(); } else cur += c;
    }
    if (!cur.empty()) param(cur);
    return true;
}

} // namespace

bool readSlangVertexInputNames(const std::string& text, const std::string& entry,
                               std::vector<std::pair<std::string, std::string>>& inputs,
                               std::string& error) {
    inputs.clear();
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        error = std::string("Slang's reflection is not JSON: ") + e.what();
        return false;
    }
    const nlohmann::json* ep = nullptr;
    if (j.is_object() && j.contains("entryPoints") && j["entryPoints"].is_array())
        for (const auto& e : j["entryPoints"])
            if (e.is_object() && e.value("name", std::string{}) == entry) ep = &e;
    if (!ep) { error = "Slang's reflection has no entry point \"" + entry + "\""; return false; }
    if (ep->value("stage", std::string{}) != "vertex") return true;

    // (name, semantic) of every varying input, through struct fields.
    std::function<void(const nlohmann::json&)> walk = [&](const nlohmann::json& v) {
        if (!v.is_object()) return;
        const auto& bind = v.value("binding", nlohmann::json::object());
        if (bind.value("kind", std::string{}) != "varyingInput") return;
        const auto& type = v.value("type", nlohmann::json::object());
        if (type.value("kind", std::string{}) == "struct") {
            for (const auto& f : type.value("fields", nlohmann::json::array())) walk(f);
            return;
        }
        std::string sem = v.value("semanticName", std::string{});
        if (v.contains("semanticIndex")) sem += std::to_string(v.value("semanticIndex", 0u));
        inputs.emplace_back(v.value("name", std::string{}), sem);
    };
    if (ep->contains("parameters") && (*ep)["parameters"].is_array())
        for (const auto& p : (*ep)["parameters"]) walk(p);
    return true;
}

bool readSlangVertexInputs(const std::string& text, const std::string& wgsl,
                           const std::string& entry,
                           std::vector<assetlib::ShaderVertexInput>& out, std::string& error) {
    out.clear();
    std::vector<std::pair<std::string, std::string>> inputs;
    if (!readSlangVertexInputNames(text, entry, inputs, error)) return false;
    if (inputs.empty()) return true;

    std::map<std::string, uint32_t> located;
    if (!wgslEntryLocations(wgsl, entry, located, error)) return false;

    uint32_t seen = 0;
    for (const auto& [name, sem] : inputs) {
        const uint32_t flag = assetlib::vertexFlagForSemantic(sem);
        if (!flag) {
            error = "vertex input \"" + name + "\" has semantic \"" + sem + "\", which names no "
                    "cooked vertex attribute (POSITION, NORMAL, TANGENT, TEXCOORD0, TEXCOORD1, "
                    "COLOR, BLENDINDICES, BLENDWEIGHT)";
            return false;
        }
        if (seen & flag) { error = "two vertex inputs read " + sem; return false; }
        seen |= flag;
        const std::pair<const std::string, uint32_t>* hit = nullptr;
        for (const auto& kv : located)
            if (slangBase(kv.first) == name) {
                if (hit) {
                    error = "two vertex inputs are named \"" + name + "\"; the WGSL cannot say "
                            "which is at which location";
                    return false;
                }
                hit = &kv;
            }
        if (!hit) {
            error = "vertex input \"" + name + "\" (" + sem + ") has no @location in the WGSL";
            return false;
        }
        out.push_back({flag, hit->second});
    }
    return true;
}

} // namespace shadercook
