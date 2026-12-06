// include/eng/eng_ui.h: a game's UI on libgui (WO-067, docs/contracts/game-ui.md).
// The engine's one GameUi (runtime/ui/game_ui.h), reached from any world of
// the runtime. Built without game UI, every call is ENG_ERROR_UNSUPPORTED.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "runtime/runtime.h"

#if ENGINE_WITH_GAME_UI
#include "runtime/platform/platform.h"
#include "runtime/ui/game_ui.h"

#include <libgui.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

namespace {

EngResult fail(EngResult code, std::string msg) {
    engInternalSetError(std::move(msg));
    return code;
}
template <class F>
EngResult guard(F&& f) noexcept {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        engInternalSetError("out of memory inside the engine");
    } catch (const std::exception& e) {
        engInternalSetError(std::string("internal error: ") + e.what());
    } catch (...) {
        engInternalSetError("internal error: an exception reached the C boundary");
    }
    return ENG_ERROR_INTERNAL;
}

#if ENGINE_WITH_GAME_UI
// The runtime's UI, made on first use. UNSUPPORTED, by name, when it has none.
EngResult uiOf(EngWorld* w, GameUi** out) {
    *out = nullptr;
    if (EngResult r = engInternalCheckWorld(w); r != ENG_OK) return r;
    EngineRuntime* rt = engInternalWorldRuntime(w);
    if (!rt) return fail(ENG_ERROR_UNSUPPORTED, "this world has no engine runtime, so no window to show UI in");
    if (rt->headless()) return fail(ENG_ERROR_UNSUPPORTED, "this engine has no window (headless): no UI is shown");
    *out = rt->gameUi();
    return *out ? ENG_OK : fail(ENG_ERROR_UNSUPPORTED, "this engine could not make its UI (see the log)");
}
#else
EngResult uiOf(EngWorld* w, void**) {
    if (EngResult r = engInternalCheckWorld(w); r != ENG_OK) return r;
    return fail(ENG_ERROR_UNSUPPORTED, "this engine was built without game UI (ENGINE_WITH_GAME_UI)");
}
#endif

#if ENGINE_WITH_GAME_UI
// The window in libgui's logical units, and its pixels per unit.
void windowMetrics(EngineRuntime* rt, float& w, float& h, float& scale) {
    int ww = 0, wh = 0, fw = 0, fh = 0;
    rt->platform().windowSize(ww, wh);
    rt->platform().framebufferSize(fw, fh);
    if (ww <= 0 || wh <= 0) { ww = fw; wh = fh; }   // no logical size: one unit per pixel
    const float sc = ww > 0 ? (float)fw / (float)ww : 1.0f;
    w = (float)std::max(ww, 1);
    h = (float)std::max(wh, 1);
    scale = sc > 0.0f ? sc : 1.0f;
}
#endif

}  // namespace

EngResult engUiBeginFrame(EngWorld* w, EngUiFrame* out) {
    return guard([&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (out->struct_size < sizeof(uint32_t))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "the output struct's struct_size is not set (start it with ENG_INIT)");
        // Whatever happens, the caller's ui is NULL unless this succeeds.
        if (out->struct_size >= offsetof(EngUiFrame, ui) + sizeof(out->ui)) out->ui = nullptr;
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        if (ui->inFrame()) return fail(ENG_ERROR_REFUSED, "a UI frame is already begun: engUiEndFrame it first");
        EngUiFrame f{};
        windowMetrics(engInternalWorldRuntime(w), f.width, f.height, f.scale);
        f.struct_size = out->struct_size;
        f.libgui_abi_version = libgui_abi_version();
        f.wants_pointer = ui->wantsPointer() ? ENG_TRUE : ENG_FALSE;
        f.wants_keyboard = ui->wantsKeyboard() ? ENG_TRUE : ENG_FALSE;
        f.drawn = ui->drawn() ? ENG_TRUE : ENG_FALSE;
        f.ui = ui->beginFrame(f.width, f.height, f.scale);
        if (!f.ui) return fail(ENG_ERROR_INTERNAL, "the UI frame did not begin");
        std::memcpy(out, &f, std::min<size_t>(out->struct_size, sizeof f));
        return ENG_OK;
#else
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiEndFrame(EngWorld* w) {
    return guard([&]() -> EngResult {
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        if (!ui->endFrame()) return fail(ENG_ERROR_REFUSED, "no UI frame is begun");
        return ENG_OK;
#else
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiNeedsFrame(EngWorld* w, EngBool* out) {
    return guard([&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_needed is NULL");
        *out = ENG_FALSE;
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        float fw = 0, fh = 0, sc = 1;
        windowMetrics(engInternalWorldRuntime(w), fw, fh, sc);
        *out = ui->needsFrame(fw, fh, sc) ? ENG_TRUE : ENG_FALSE;
        return ENG_OK;
#else
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiPushNav(EngWorld* w, EngUiNav nav, EngBool pressed) {
    return guard([&]() -> EngResult {
        if (nav > ENG_UI_NAV_BACK)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "nav " + std::to_string(nav) + " is not an ENG_UI_NAV_* value");
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        ui->pushNav((UiNav)nav, pressed != ENG_FALSE);
        return ENG_OK;
#else
        (void)pressed;
        return uiOf(w, nullptr);
#endif
    });
}

// ── Panels ──────────────────────────────────────────────────────────────────
#if ENGINE_WITH_GAME_UI
namespace {
EngResult panelOf(EngWorld* w, EngUiPanel panel, GameUi** out) {
    if (EngResult r = uiOf(w, out); r != ENG_OK) return r;
    if (!panel || !(*out)->hasPanel(panel))
        return fail(ENG_ERROR_NOT_FOUND, "no UI panel " + std::to_string(panel) + " (never made, or destroyed)");
    return ENG_OK;
}
}  // namespace
#endif

EngResult engUiCreatePanel(EngWorld* w, const EngUiPanelDesc* desc, EngUiPanel* out_panel,
                           uint32_t* out_material) {
    return guard([&]() -> EngResult {
        if (out_panel) *out_panel = 0;
        if (out_material) *out_material = 0;
        if (!desc || !out_panel || !out_material)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "desc, out_panel and out_material are required");
        if (desc->struct_size < sizeof(EngUiPanelDesc))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "the desc's struct_size is not set (start it with ENG_INIT)");
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        if (EngResult r = engInternalCheckEntity(w, desc->entity); r != ENG_OK) return r;
        const float scale = desc->scale == 0.0f ? 2.0f : desc->scale;
        GameUi::PanelPlace place;
        place.world = engInternalWorldFlecs(w);
        place.entity = desc->entity;
        uint32_t material = 0;
        std::string error;
        const uint32_t id = ui->createPanel(desc->width, desc->height, scale, place, material, error);
        if (!id) return fail(ENG_ERROR_INVALID_ARGUMENT, error);
        if (ui->drawn() && !material) {   // the renderer refused it (see the log)
            ui->destroyPanel(id);
            return fail(ENG_ERROR_REFUSED, "the renderer draws no more UI panels (see the log)");
        }
        *out_panel = id;
        *out_material = material;
        return ENG_OK;
#else
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiDestroyPanel(EngWorld* w, EngUiPanel panel) {
    return guard([&]() -> EngResult {
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = panelOf(w, panel, &ui); r != ENG_OK) return r;
        if (ui->panelInFrameOf(panel)) return fail(ENG_ERROR_REFUSED, "the panel's frame is begun: end it first");
        ui->destroyPanel(panel);
        return ENG_OK;
#else
        (void)panel;
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiBeginPanelFrame(EngWorld* w, EngUiPanel panel, EngUiFrame* out) {
    return guard([&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (out->struct_size < sizeof(uint32_t))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "the output struct's struct_size is not set (start it with ENG_INIT)");
        if (out->struct_size >= offsetof(EngUiFrame, ui) + sizeof(out->ui)) out->ui = nullptr;
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = panelOf(w, panel, &ui); r != ENG_OK) return r;
        if (ui->panelInFrameOf(panel)) return fail(ENG_ERROR_REFUSED, "the panel's frame is already begun: engUiEndPanelFrame it first");
        EngUiFrame f{};
        f.struct_size = out->struct_size;
        f.libgui_abi_version = libgui_abi_version();
        f.width = ui->panelWidth(panel);
        f.height = ui->panelHeight(panel);
        f.scale = ui->panelScale(panel);
        f.wants_pointer = ui->pointerPanel() == panel ? ENG_TRUE : ENG_FALSE;
        f.wants_keyboard = ENG_FALSE;
        f.drawn = ui->panelDrawn(panel) ? ENG_TRUE : ENG_FALSE;
        f.ui = ui->beginPanelFrame(panel);
        if (!f.ui) return fail(ENG_ERROR_INTERNAL, "the panel's frame did not begin");
        std::memcpy(out, &f, std::min<size_t>(out->struct_size, sizeof f));
        return ENG_OK;
#else
        (void)panel;
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiEndPanelFrame(EngWorld* w, EngUiPanel panel) {
    return guard([&]() -> EngResult {
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = panelOf(w, panel, &ui); r != ENG_OK) return r;
        if (!ui->endPanelFrame(panel)) return fail(ENG_ERROR_REFUSED, "no frame of this panel is begun");
        return ENG_OK;
#else
        (void)panel;
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiPanelNeedsFrame(EngWorld* w, EngUiPanel panel, EngBool* out) {
    return guard([&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_needed is NULL");
        *out = ENG_FALSE;
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = panelOf(w, panel, &ui); r != ENG_OK) return r;
        *out = ui->panelNeedsFrame(panel) ? ENG_TRUE : ENG_FALSE;
        return ENG_OK;
#else
        (void)panel;
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiCreateImage(EngWorld* w, const EngUiImageDesc* desc, EngUiImage* out_image) {
    return guard([&]() -> EngResult {
        if (out_image) *out_image = 0;
        if (!desc || !out_image) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc and out_image are required");
        if (desc->struct_size < sizeof(EngUiImageDesc))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "the desc's struct_size is not set (start it with ENG_INIT)");
        if (!desc->pixels || !desc->width || !desc->height)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "an image needs a width, a height and its pixels");
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        if (desc->width > 16384 || desc->height > 16384)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "an image is at most 16384 pixels a side");
        const size_t tight = (size_t)desc->width * 4;
        if (desc->row_bytes && desc->row_bytes < tight)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "row_bytes is shorter than a row of width * 4 bytes");
        // Rows with a stride are packed here: the renderer takes them tight.
        std::vector<uint8_t> packed;
        const void* pixels = desc->pixels;
        if (desc->row_bytes && desc->row_bytes != tight) {
            packed.resize(tight * desc->height);
            for (uint32_t y = 0; y < desc->height; ++y)
                std::memcpy(packed.data() + tight * y, (const uint8_t*)desc->pixels + (size_t)desc->row_bytes * y, tight);
            pixels = packed.data();
        }
        std::string error;
        const uint64_t id = ui->createImage(desc->width, desc->height, pixels, error);
        if (!id) return fail(ENG_ERROR_REFUSED, error);
        *out_image = id;
        return ENG_OK;
#else
        return uiOf(w, nullptr);
#endif
    });
}

EngResult engUiDestroyImage(EngWorld* w, EngUiImage image) {
    return guard([&]() -> EngResult {
#if ENGINE_WITH_GAME_UI
        GameUi* ui = nullptr;
        if (EngResult r = uiOf(w, &ui); r != ENG_OK) return r;
        if (!ui->destroyImage(image))
            return fail(ENG_ERROR_NOT_FOUND, "no UI image " + std::to_string(image) + " (never made, or destroyed)");
        return ENG_OK;
#else
        (void)image;
        return uiOf(w, nullptr);
#endif
    });
}
