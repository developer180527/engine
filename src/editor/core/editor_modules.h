#pragma once
// ── editor_modules — kits' editor parts (eng_editor.h, WO-137) ───────────────
// The GUI-free half: which parts are loaded, the windows and Tools menu items
// they added, and the engEditor* functions themselves. A front end draws the
// windows as dock tabs (each by its key, "tool:<part>/<id>"), lists the items
// in its Tools menu, and calls draw() and run(); editor_modules_test drives it
// headless.
//
// The engEditor* functions are reached only through engGetProc, which asks
// this host once one exists (engInternalExtraProcs): a player makes none, so
// it has none of them. They are this file's own statics, not symbols named
// engEditor*, so nothing links against them by accident.
//
// A part's library is opened in place and never closed: windows and items
// point into its code, and the engine never unmaps a module (module_loader.h,
// "the graveyard"). Reloading a part is a later slice.
#include <eng_editor/eng_editor.h>

#include "capi/eng_internal.h"
#include "core/logger.h"
#include "core/os/os_system.h"
#include "project/project_context.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace edmod { class Host; }

struct EngEditor {
    edmod::Host* host = nullptr;
    size_t part = 0;          // index into Host::parts()
};

namespace edmod {

struct Part {
    std::string kit;          // the project's kit name
    std::filesystem::path path;
    std::string name, version;
    EngEditorModuleDesc desc{};
    void* state = nullptr;
    bool loaded = false;
    std::string error;        // why not, when not
};

struct Window {
    size_t part = 0;
    std::string id, title;
    std::string key;          // "tool:<part name>/<id>": the dock tab's name, saved in the layout
    void (*draw)(EngEditor*, LibguiUi*, void*) = nullptr;
    void* user = nullptr;
};

struct MenuItem {
    size_t part = 0;
    std::string label;
    void (*run)(EngEditor*, void*) = nullptr;
    void* user = nullptr;
};

class Host {
public:
    Host() {
        self() = this;
        engInternalExtraProcs() = &procByName;
    }
    ~Host() {
        unloadAll();
        if (self() == this) {
            self() = nullptr;
            engInternalExtraProcs() = nullptr;
        }
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // Every enabled kit's editor part, in the project's order. One that
    // fails is logged by name and listed with its reason; the rest load.
    void load(const ProjectContext& project) {
        for (const ProjectContext::Kit& k : project.kits) {
            if (!k.enabled || k.editor.empty()) continue;
            std::filesystem::path p(k.editor);
            if (!p.is_absolute()) p = project.projectRoot / p;
            loadPart(k.name, p);
        }
    }
    // Loads one part's library. False, with Part::error, when it is not.
    bool loadPart(const std::string& kit, const std::filesystem::path& path) {
        Part part;
        part.kit = kit;
        part.path = path;
        const auto refuse = [&](std::string why) {
            part.error = std::move(why);
            LOG_ERROR("Editor", "kit '%s': editor part %s not loaded: %s", kit.c_str(),
                      path.string().c_str(), part.error.c_str());
            m_parts.push_back(std::move(part));
            m_editors.push_back(nullptr);   // aligned with m_parts
            return false;
        };
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) return refuse("the file does not exist");
        engine::os::Library lib = engine::os::openLibrary(path);
        if (!lib) return refuse(engine::os::libraryError());
        auto entry = reinterpret_cast<EngEditorModuleEntryFn>(engine::os::librarySymbol(lib, "engEditorModuleEntry"));
        if (!entry) return refuse("it exports no engEditorModuleEntry (eng_editor.h)");
        const EngEditorModuleDesc* in = nullptr;
        if (const std::string threw = engInternalThrown([&] { in = entry(&engGetProc); }); !threw.empty())
            return refuse("engEditorModuleEntry threw " + threw);
        if (!in) return refuse("engEditorModuleEntry returned NULL: the part refused to load");
        if (in->struct_size < sizeof(uint32_t)) return refuse("its description has no struct_size");
        std::memcpy(&part.desc, in, std::min<size_t>(in->struct_size, sizeof part.desc));
        const EngEditorModuleDesc& d = part.desc;
        if (d.api_version >> 16 != ENG_API_VERSION_MAJOR || (d.api_version & 0xFFFF) > ENG_API_VERSION_MINOR)
            return refuse("built against API version " + std::to_string(d.api_version >> 16) + "." +
                          std::to_string(d.api_version & 0xFFFF) + ", and this editor is " +
                          std::to_string(ENG_API_VERSION_MAJOR) + "." + std::to_string(ENG_API_VERSION_MINOR));
        if (!d.name || !*d.name || engInternalCheckText(d.name, "name") != ENG_OK) return refuse("it has no name");
        for (const Part& other : m_parts)
            if (other.loaded && other.name == d.name)
                return refuse("another kit's editor part is named '" + other.name + "' (kit '" + other.kit + "')");
        part.name = d.name;
        part.version = d.version && engInternalCheckText(d.version, "version") == ENG_OK ? d.version : "";
        m_parts.push_back(std::move(part));
        const size_t at = m_parts.size() - 1;
        m_editors.push_back(std::make_unique<EngEditor>(EngEditor{this, at}));

        Part& p = m_parts[at];
        p.loaded = true;   // its own calls in on_load are allowed while m_loading names it
        if (p.desc.on_load) {
            m_loading = at;
            engInternalSetError("");
            EngResult r = ENG_ERROR_INTERNAL;
            const std::string threw = engInternalThrown([&] { r = p.desc.on_load(editorFor(at), &p.state); });
            m_loading = kNone;
            if (!threw.empty()) { r = ENG_ERROR_INTERNAL; engInternalSetError("it threw " + threw); }
            if (r != ENG_OK) {
                const char* why = engGetLastErrorMessage();
                p.loaded = false;
                p.error = "on_load failed (" + std::to_string((int)r) + ")" + (why && *why ? std::string(": ") + why : "");
                dropAddedBy(at);
                LOG_ERROR("Editor", "kit '%s': editor part '%s' not loaded: %s", p.kit.c_str(), p.name.c_str(),
                          p.error.c_str());
                return false;
            }
        }
        LOG_SUCCESS("Editor", "kit '%s': editor part '%s' %s loaded (%zu window(s), %zu menu item(s))",
                    p.kit.c_str(), p.name.c_str(), p.version.c_str(), countWindows(at), countItems(at));
        return true;
    }

    // At the project's close: windows and items first, then on_unload, in
    // reverse order of loading.
    void unloadAll() {
        m_windows.clear();
        m_items.clear();
        m_open.clear();
        for (size_t i = m_parts.size(); i-- > 0;) {
            Part& p = m_parts[i];
            if (!p.loaded) continue;
            p.loaded = false;
            if (p.desc.on_unload) {
                const std::string threw = engInternalThrown([&] { p.desc.on_unload(editorFor(i), p.state); });
                if (!threw.empty()) LOG_ERROR("Editor", "editor part '%s': on_unload threw %s", p.name.c_str(), threw.c_str());
            }
        }
        m_parts.clear();
        m_editors.clear();
    }

    const std::vector<Part>& parts() const { return m_parts; }
    const std::vector<Window>& windows() const { return m_windows; }
    const std::vector<MenuItem>& menuItems() const { return m_items; }
    const Window* window(const std::string& key) const {
        for (const Window& w : m_windows) if (w.key == key) return &w;
        return nullptr;
    }

    // Windows a part asked to show (engEditorOpenWindow), by key, oldest first.
    std::vector<std::string> takeOpenRequests() { return std::exchange(m_open, {}); }

    // Builds a window's contents on ui. False for a key no loaded part has.
    bool draw(const std::string& key, LibguiUi* ui) {
        const Window* w = window(key);
        if (!w || !ui) return false;
        const Window copy = *w;   // a draw that adds nothing can still not move the list under itself
        const std::string threw = engInternalThrown([&] { copy.draw(editorFor(copy.part), ui, copy.user); });
        if (!threw.empty()) LOG_ERROR("Editor", "editor part '%s': window '%s' threw %s",
                                      m_parts[copy.part].name.c_str(), copy.id.c_str(), threw.c_str());
        return true;
    }
    // Runs a Tools menu item, by its index in menuItems().
    bool run(size_t index) {
        if (index >= m_items.size()) return false;
        const MenuItem item = m_items[index];
        const std::string threw = engInternalThrown([&] { item.run(editorFor(item.part), item.user); });
        if (!threw.empty()) LOG_ERROR("Editor", "editor part '%s': menu item '%s' threw %s",
                                      m_parts[item.part].name.c_str(), item.label.c_str(), threw.c_str());
        return true;
    }

private:
    static constexpr size_t kNone = ~size_t(0);
    static Host*& self() { static Host* h = nullptr; return h; }
    EngEditor* editorFor(size_t part) { return part < m_editors.size() ? m_editors[part].get() : nullptr; }

    size_t countWindows(size_t part) const {
        size_t n = 0;
        for (const Window& w : m_windows) n += w.part == part;
        return n;
    }
    size_t countItems(size_t part) const {
        size_t n = 0;
        for (const MenuItem& m : m_items) n += m.part == part;
        return n;
    }
    void dropAddedBy(size_t part) {
        std::erase_if(m_windows, [&](const Window& w) { return w.part == part; });
        std::erase_if(m_items, [&](const MenuItem& m) { return m.part == part; });
    }

    // ── The engEditor* functions ─────────────────────────────────────────────
    static EngResult fail(EngResult r, std::string why) {
        engInternalSetError(std::move(why));
        return r;
    }
    // The part an EngEditor names, if it is loaded and this host's.
    static Host* check(EngEditor* e, const char* fn, EngResult& r) {
        r = ENG_OK;
        Host* h = self();
        if (!e || !h || e->host != h || e->part >= h->m_parts.size() || !h->m_parts[e->part].loaded) {
            r = fail(ENG_ERROR_INVALID_ARGUMENT, std::string(fn) + ": editor is NULL, or not a loaded part's");
            return nullptr;
        }
        engInternalSetError("");
        return h;
    }
    static EngResult addWindow(EngEditor* e, const EngEditorWindowDesc* in) {
        EngResult r;
        Host* h = check(e, "engEditorAddWindow", r);
        if (!h) return r;
        if (h->m_loading != e->part) return fail(ENG_ERROR_REFUSED, "engEditorAddWindow: only from on_load");
        if (!in || in->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size (ENG_INIT)");
        EngEditorWindowDesc d{};
        std::memcpy(&d, in, std::min<size_t>(in->struct_size, sizeof d));
        if (d.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, "reserved must be zero");
        if (!d.id || !*d.id || engInternalCheckText(d.id, "id") != ENG_OK) return fail(ENG_ERROR_INVALID_ARGUMENT, "the window has no id");
        if (!d.title || !*d.title || engInternalCheckText(d.title, "title") != ENG_OK) return fail(ENG_ERROR_INVALID_ARGUMENT, "window '" + std::string(d.id) + "' has no title");
        if (!d.draw) return fail(ENG_ERROR_INVALID_ARGUMENT, "window '" + std::string(d.id) + "' has no draw");
        const std::string key = "tool:" + h->m_parts[e->part].name + "/" + d.id;
        if (h->window(key)) return fail(ENG_ERROR_REFUSED, "window '" + std::string(d.id) + "' is added twice");
        h->m_windows.push_back({e->part, d.id, d.title, key, d.draw, d.user});
        return ENG_OK;
    }
    static EngResult openWindow(EngEditor* e, const char* id) {
        EngResult r;
        Host* h = check(e, "engEditorOpenWindow", r);
        if (!h) return r;
        if (!id || engInternalCheckText(id, "id") != ENG_OK) return fail(ENG_ERROR_INVALID_ARGUMENT, "id is NULL");
        const std::string key = "tool:" + h->m_parts[e->part].name + "/" + id;
        if (!h->window(key)) return fail(ENG_ERROR_NOT_FOUND, "no window '" + std::string(id) + "' in this part");
        h->m_open.push_back(key);
        return ENG_OK;
    }
    static EngResult addMenuItem(EngEditor* e, const EngEditorMenuItemDesc* in) {
        EngResult r;
        Host* h = check(e, "engEditorAddMenuItem", r);
        if (!h) return r;
        if (h->m_loading != e->part) return fail(ENG_ERROR_REFUSED, "engEditorAddMenuItem: only from on_load");
        if (!in || in->struct_size < sizeof(uint32_t)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size (ENG_INIT)");
        EngEditorMenuItemDesc d{};
        std::memcpy(&d, in, std::min<size_t>(in->struct_size, sizeof d));
        if (d.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, "reserved must be zero");
        if (!d.label || !*d.label || engInternalCheckText(d.label, "label") != ENG_OK) return fail(ENG_ERROR_INVALID_ARGUMENT, "the item has no label");
        if (!d.run) return fail(ENG_ERROR_INVALID_ARGUMENT, "item '" + std::string(d.label) + "' has no run");
        h->m_items.push_back({e->part, d.label, d.run, d.user});
        return ENG_OK;
    }
    static EngProc procByName(const char* name) {
        if (!self()) return nullptr;
        if (std::strcmp(name, "engEditorAddWindow") == 0) return reinterpret_cast<EngProc>(&addWindow);
        if (std::strcmp(name, "engEditorOpenWindow") == 0) return reinterpret_cast<EngProc>(&openWindow);
        if (std::strcmp(name, "engEditorAddMenuItem") == 0) return reinterpret_cast<EngProc>(&addMenuItem);
        return nullptr;
    }

    std::vector<Part> m_parts;
    std::vector<std::unique_ptr<EngEditor>> m_editors;   // one per part, stable addresses
    std::vector<Window> m_windows;
    std::vector<MenuItem> m_items;
    std::vector<std::string> m_open;
    size_t m_loading = kNone;
};

}  // namespace edmod
