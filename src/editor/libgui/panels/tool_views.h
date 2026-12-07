#pragma once
// ── The tool panels on libgui (WO-105) ──────────────────────────────────────
// The libgui front ends of the editor's tool-panel models: Console (Log and
// Terminal), Internal Console, Stats, Profiler, Plug-ins, Input Bindings,
// Project Settings, and one tab per script opened from the Assets panel. Each
// keeps only widget state; what it shows and does is the model's
// (src/editor/panels/*/model.h), shared with the ImGui editor. First written
// for the owner's sandbox (experiments/libgui_sandbox/tool_views.cpp).
//
// The Plug-ins panel's per-plugin windows are plugin_view.h: Open on a row
// asks for one (takeOpen), and the editor makes it a tab.
#include "assets/cookers/cook_service.h"
#include "editor/core/session.h"
#include "editor/panels/console/model.h"
#include "editor/panels/input_bindings/model.h"
#include "editor/panels/plugins/model.h"
#include "editor/panels/profiler/model.h"
#include "editor/panels/project_settings/model.h"
#include "editor/panels/script_viewer/model.h"
#include "editor/panels/terminal/model.h"
#include "runtime/platform/ui_input.h"
#include "runtime/runtime.h"

#include <libgui.hpp>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace edlg {

// What every tool view may need this frame.
struct ToolContext {
    EngineRuntime* runtime = nullptr;
    EditorSession* session = nullptr;
    CookService* cook = nullptr;
    const std::vector<uiin::Event>* keys = nullptr;   // this window's key events, after the widgets
    float frameMs = 0.0f;                             // time since the last drawn frame
    float workMs = 0.0f;                              // what drawing a frame costs (averaged)
};

namespace tv {
constexpr float kTextSize = 13.0f;
inline LibguiColor lg(edui::Color c) { return {c.r, c.g, c.b, c.a}; }
inline const edui::Color kMuted{0.40f, 0.40f, 0.40f, 1.0f};
inline const edui::Color kText{0.86f, 0.86f, 0.86f, 1.0f};
inline const edui::Color kAmber{1.0f, 0.8f, 0.2f, 1.0f};
inline const edui::Color kGood{0.4f, 1.0f, 0.4f, 1.0f};
inline const edui::Color kBad{1.0f, 0.3f, 0.3f, 1.0f};

inline LibguiLayout row() { return libgui::Layout::row().width(libgui::grow()).height(libgui::fit()).gap(6.0f).align(0, 1); }
inline LibguiLayout col() {
    return libgui::Layout::column().width(libgui::grow()).height(libgui::grow()).padding(8.0f).gap(4.0f);
}

// A text field the model owns as std::string, at a fixed width.
inline void field(libgui::Ui& ui, const char* key, std::string& s, const char* placeholder, float w) {
    auto _c = ui.container(libgui::id(key), libgui::Layout::row().width(libgui::fixed(w)).height(libgui::fit()),
                           libgui::Frame::none());
    ui.text_input(key, s, placeholder);
}

// A row of coloured text spans in one leaf (a label takes one colour; a log
// line has three).
struct Span {
    std::string text;
    edui::Color color;
};
inline void spanRow(libgui::Ui& ui, uint64_t key, const std::vector<Span>& spans, float height = 18.0f) {
    ui.add_leaf(key, libgui::Layout::row().width(libgui::grow()).height(libgui::fixed(height)), false,
                [spans, height](LibguiPainter* p, LibguiRect r) {
                    float x = r.x;
                    for (const Span& s : spans) {
                        float w = 0, h = 0;
                        libgui_painter_measure(p, kTextSize, s.text.c_str(), &w, &h);
                        libgui_painter_text(p, x, r.y + (height - h) * 0.5f, kTextSize, lg(s.color), s.text.c_str());
                        x += w;
                    }
                });
}

inline std::vector<Span> logSpans(const console::Line& l, bool withFrame) {
    char ts[48];
    if (withFrame) std::snprintf(ts, sizeof ts, "[%6.2f|f%llu] ", l.t, (unsigned long long)l.frame);
    else std::snprintf(ts, sizeof ts, "[%6.2f] ", l.t);
    const edui::Color c = console::levelColor(l.level);
    return {{ts, kMuted}, {"[" + l.cat + "] ", c}, {l.msg, c}};
}

// Lines as rows in a scroll area, following the end while `follow`.
inline void logRows(libgui::Ui& ui, const char* key, const std::vector<console::Line>& lines, bool withFrame,
                    bool follow, size_t& lastCount) {
    auto _s = ui.scroll_area(key);
    uint64_t lastId = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        lastId = libgui::id((std::string(key) + std::to_string(i)).c_str());
        spanRow(ui, lastId, logSpans(lines[i], withFrame));
    }
    if (follow && lines.size() != lastCount && lastId) ui.scroll_to(lastId);
    lastCount = lines.size();
}
}  // namespace tv

// ── Console: the game's log, and the terminal ───────────────────────────────
class ConsoleView {
public:
    void draw(libgui::Ui& ui) {
        auto _c = ui.container(libgui::id("console"), tv::col(), libgui::Frame::none().clip());
        static const char* kTabs[] = {"Log", "Terminal"};
        libgui_segmented(ui.raw(), "console_tab", &m_tab, kTabs, 2);
        if (m_tab == 0) drawLog(ui);
        else drawTerminal(ui);
    }
    term::TerminalSession& terminal() { return m_term; }

private:
    void drawLog(libgui::Ui& ui) {
        const console::LogView::Result r = m_log.collect(1000);
        {
            auto _r = ui.container(libgui::id("console_bar"), tv::row(), libgui::Frame::none());
            if (ui.button("Clear").clicked) m_log.clear();
            ui.checkbox("Auto-scroll", m_autoScroll);
            // The levels a game builder cares about; Debug and Trace are not offered.
            for (int i = (int)elog::Level::Info; i < (int)elog::Level::Count; ++i) {
                bool on = m_log.showing((elog::Level)i);
                if (ui.checkbox(elog::levelName((elog::Level)i), on).clicked) m_log.setShowing((elog::Level)i, on);
            }
            tv::field(ui, "console_find", m_find, "Find", 160.0f);
            m_log.find() = m_find;
            // Counts, so "no errors" is a statement rather than an absence.
            char counts[64];
            std::snprintf(counts, sizeof counts, "%u error%s  %u warning%s", r.errors, r.errors == 1 ? "" : "s",
                          r.warnings, r.warnings == 1 ? "" : "s");
            tv::spanRow(ui, libgui::id("console_counts"),
                        {{counts, r.errors     ? console::levelColor(elog::Level::Error)
                                  : r.warnings ? console::levelColor(elog::Level::Warning)
                                               : tv::kMuted}});
        }
        ui.separator();
        tv::logRows(ui, "console_log", r.lines, /*withFrame*/ false, m_autoScroll, m_lastCount);
    }
    void drawTerminal(libgui::Ui& ui) {
        {
            auto _s = ui.scroll_area("term_out");
            uint64_t lastId = 0;
            for (size_t i = 0; i < m_term.history.size(); ++i) {
                lastId = libgui::id(("term" + std::to_string(i)).c_str());
                tv::spanRow(ui, lastId, {{m_term.history[i], term::TerminalSession::lineColor(m_term.history[i])}});
            }
            if (m_term.scrollToBottom && lastId) { ui.scroll_to(lastId); m_term.scrollToBottom = false; }
        }
        auto _r = ui.container(libgui::id("term_in"), tv::row(), libgui::Frame::none());
        const LibguiTextResponse t = ui.text_input("term_cmd", m_input, "command");
        if (ui.button("Run").clicked || t.submitted) { m_term.runCommand(m_input); m_input.clear(); }
    }

    console::LogView m_log{console::Audience::Game};
    term::TerminalSession m_term;
    uint64_t m_tab = 0;   // 0 Log, 1 Terminal
    bool m_autoScroll = true;
    std::string m_find, m_input;
    size_t m_lastCount = 0;
};

// ── Internal Console: the engine's own log, recorded only while shown ───────
class InternalConsoleView {
public:
    // `open` drives the demand gating: engine detail is recorded only while open.
    void draw(libgui::Ui& ui, bool open) {
        m_watch.update(open);
        if (!open) return;
        auto _c = ui.container(libgui::id("iconsole"), tv::col(), libgui::Frame::none().clip());
        {
            auto _r = ui.container(libgui::id("ic_bar"), tv::row(), libgui::Frame::none());
            if (ui.button("Clear").clicked) m_log.clear();
            ui.checkbox("Auto-scroll", m_autoScroll);
            ui.checkbox("Engine only", m_log.engineOnly());
            if (ui.button("Watch all").clicked) elog::watchAll();
            bool pinned = elog::verbosePinned();
            if (ui.checkbox("Keep recording", pinned).clicked) elog::pinVerbose(pinned);
            char ring[96];
            std::snprintf(ring, sizeof ring, "ring %llu/%u   %llu evicted   %llu truncated",
                          (unsigned long long)(elog::written() - elog::oldest()), elog::kSlots,
                          (unsigned long long)elog::evicted(), (unsigned long long)elog::truncated());
            ui.label_muted(ring);
        }
        // Subsystems: solo one, or set its levels. Unchecked levels are never formatted.
        ui.section("Subsystems");
        {
            auto _s = ui.container(libgui::id("ic_cats_box"),
                                   libgui::Layout::column().width(libgui::grow()).height(libgui::fixed(170.0f)),
                                   libgui::Frame::none());
            auto _sc = ui.scroll_area("ic_cats");
            for (int i = 0; i < elog::categoryCount(); ++i) {
                elog::Category& c = elog::categoryAt(i);
                const char* name = c.name.load(std::memory_order_acquire);
                if (!name) continue;
                auto _r = ui.container(libgui::id(("cat" + std::to_string(i)).c_str()), tv::row(), libgui::Frame::none());
                char meta[96];
                std::snprintf(meta, sizeof meta, "%s  %s  %llu", name,
                              elog::audienceOf(c) == elog::Audience::Game ? "game" : "engine",
                              (unsigned long long)c.written.load(std::memory_order_relaxed));
                ui.label(meta);
                if (ui.button("Solo").clicked) elog::solo(&c);
                for (int l = (int)elog::Level::Trace; l < (int)elog::Level::Count; ++l) {
                    bool on = (c.mask.load(std::memory_order_relaxed) & elog::levelBit((elog::Level)l)) != 0;
                    if (ui.checkbox(elog::levelName((elog::Level)l), on).clicked) elog::setLevel(c, (elog::Level)l, on);
                }
            }
        }
        {
            auto _r = ui.container(libgui::id("ic_filters"), tv::row(), libgui::Frame::none());
            for (int i = 0; i < (int)elog::Level::Count; ++i) {
                bool on = m_log.showing((elog::Level)i);
                if (ui.checkbox(elog::levelName((elog::Level)i), on).clicked) m_log.setShowing((elog::Level)i, on);
            }
            tv::field(ui, "ic_find", m_find, "Find", 180.0f);
            m_log.find() = m_find;
        }
        ui.separator();
        tv::logRows(ui, "ic_log", m_log.collect(1000).lines, /*withFrame*/ true, m_autoScroll, m_lastCount);
    }

    void setOpen(bool open) { m_watch.update(open); }

private:
    console::LogView m_log{console::Audience::Engine};
    console::WatchWhileOpen m_watch;
    std::string m_find;
    bool m_autoScroll = true;
    size_t m_lastCount = 0;
};

// ── Stats: frame time, the camera, the cooker ───────────────────────────────
class StatsView {
public:
    void draw(libgui::Ui& ui, const ToolContext& tc) {
        auto _c = ui.container(libgui::id("stats"), tv::col(), libgui::Frame::none().clip());
        char buf[128];
        // What a frame costs, and how often one is drawn: not the same thing.
        // Editing, the editor draws only when something changes, so the
        // redraw rate is low on purpose while nothing moves; it was shown as
        // "FPS" and read as the editor being slow. In Play it draws every
        // frame, and the rate is the game's.
        std::snprintf(buf, sizeof buf, "Frame work: %.2f ms (%.0f fps possible)", tc.workMs,
                      tc.workMs > 0 ? 1000.0f / tc.workMs : 0.0f);
        ui.label(buf);
        std::snprintf(buf, sizeof buf, "Redraws: %.0f / s%s", tc.frameMs > 0 ? 1000.0f / tc.frameMs : 0.0f,
                      tc.session && !tc.session->playing() ? "  (only on change while editing)" : "");
        ui.label(buf);
        if (tc.session) {
#if !defined(NDEBUG)
            // The redraw indicator: it turns once a frame, so drawing for
            // nothing shows at once, and it names the reason.
            std::snprintf(buf, sizeof buf, "Redraw: %c  %s", "|/-\\"[tc.session->redraw().frames() % 4],
                          tc.session->redraw().why());
            ui.label(buf);
#endif
            const EditorCamera& cam = tc.session->camera();
            std::snprintf(buf, sizeof buf, "Camera: (%.2f, %.2f, %.2f)", cam.position.x, cam.position.y, cam.position.z);
            ui.label(buf);
            std::snprintf(buf, sizeof buf, "Yaw: %.2f  Pitch: %.2f", cam.yaw, cam.pitch);
            ui.label(buf);
        }
        ui.separator();
        ui.label_muted("Hold RMB + WASD/QE to fly. Shift = faster.");
        if (tc.cook) {
            ui.separator();
            const CookService::Stats cs = tc.cook->stats();
            if (cs.active) {
                tv::spanRow(ui, libgui::id("cook_now"), {{"Cooking: " + cs.currentAsset, tv::kAmber}});
                std::snprintf(buf, sizeof buf, "Progress: %d / %d", cs.cooked, cs.total);
                ui.label(buf);
            } else {
                tv::spanRow(ui, libgui::id("cook_ready"), {{"Assets ready", tv::kGood}});
            }
            if (cs.failed > 0) {
                std::snprintf(buf, sizeof buf, "Failed: %d", cs.failed);
                tv::spanRow(ui, libgui::id("cook_failed"), {{buf, tv::kBad}});
            }
        }
    }
};

// ── Profiler: frame phases, the flamegraph, memory ──────────────────────────
class ProfilerView {
public:
    void draw(libgui::Ui& ui, const ToolContext& tc) {
        using libgui::fixed; using libgui::grow; using libgui::Layout;
        auto _c = ui.container(libgui::id("profiler"), tv::col(), libgui::Frame::none().clip());
        auto& profiler = prof::Profiler::get();
        auto& timer = profiler.timer();
        {
            auto _r = ui.container(libgui::id("prof_bar"), tv::row(), libgui::Frame::none());
            bool enabled = profiler.enabled();
            if (ui.checkbox("Enabled", enabled).clicked) profiler.setEnabled(enabled);
            ui.label_muted("instrumenting profiler: phase granularity");
        }
        auto _s = ui.scroll_area("prof_scroll");
        const float ms = (float)timer.lastFrameMs();
        m_hist.push(ms);
        char overlay[48];
        std::snprintf(overlay, sizeof overlay, "%.2f ms  (%.0f fps)", ms, ms > 0 ? 1000.0f / ms : 0.0f);
        ui.label(overlay);
        // Frame time as bars against a 33.3 ms (30 fps) ceiling.
        {
            const profview::FrameHistory h = m_hist;
            ui.add_leaf(libgui::id("prof_plot"), Layout::row().width(grow()).height(fixed(56.0f)), false,
                        [h](LibguiPainter* p, LibguiRect r) {
                            libgui_painter_rect(p, r, {0.18f, 0.18f, 0.18f, 1.0f}, 2.0f);
                            const float bw = r.w / profview::FrameHistory::kSize;
                            for (int i = 0; i < profview::FrameHistory::kSize; ++i) {
                                const float v = std::min(h.at(i) / 33.3f, 1.0f);
                                if (v <= 0) continue;
                                libgui_painter_rect(p, {r.x + i * bw, r.y + r.h * (1 - v), std::max(bw - 1, 1.0f), r.h * v},
                                                    {0.60f, 0.60f, 0.60f, 1.0f}, 0.0f);
                            }
                        });
        }
        const auto rows = profview::phaseRows(timer);
        ui.section("CPU: frame phases");
        if (rows.empty()) ui.label_muted(profiler.enabled() ? "No phases recorded yet." : "The profiler is off.");
        for (size_t i = 0; i < rows.size(); ++i) {
            char v[48];
            std::snprintf(v, sizeof v, "   %.3f ms   %.0f%%", rows[i].ms, rows[i].pct);
            tv::spanRow(ui, libgui::id(("phase" + std::to_string(i)).c_str()),
                        {{std::string(rows[i].depth * 3, ' ') + rows[i].name, tv::kText}, {v, tv::kMuted}});
        }
        if (!rows.empty()) {
            ui.section("Flamegraph");
            int maxDepth = 0;
            auto bars = profview::flameBars(timer, maxDepth);
            ui.add_leaf(libgui::id("prof_flame"), Layout::row().width(grow()).height(fixed((maxDepth + 1) * 18.0f + 4)),
                        false, [bars](LibguiPainter* p, LibguiRect r) {
                            for (const auto& b : bars) {
                                float x0 = r.x + b.x0 * r.w, x1 = r.x + b.x1 * r.w;
                                if (x1 - x0 < 1) x1 = x0 + 1;
                                const LibguiRect br{x0, r.y + b.depth * 18.0f, x1 - x0, 16.0f};
                                libgui_painter_rect(p, br, tv::lg(b.color), 2.0f);
                                if (x1 - x0 > 32) libgui_painter_text_left(p, br, 12.0f, {1, 1, 1, 1}, b.name);
                            }
                        });
        }
        ui.section("Memory");
        const profview::Memory m = profview::memory(profiler, tc.runtime ? &tc.runtime->frameArena() : nullptr);
        char buf[128];
        if (m.hasChannel) {
            std::snprintf(buf, sizeof buf, "C++   new %llu  free %llu  (%llu B)", (unsigned long long)m.cppAllocs,
                          (unsigned long long)m.cppFrees, (unsigned long long)m.cppBytes);
            ui.label(buf);
            std::snprintf(buf, sizeof buf, "flecs alloc %llu  free %llu", (unsigned long long)m.flecsAllocs,
                          (unsigned long long)m.flecsFrees);
            ui.label(buf);
        } else {
            ui.label_muted("No memory channel registered");
        }
        std::snprintf(buf, sizeof buf, "Frame arena: %zu / %zu KB   peak %zu KB", m.arenaUsed / 1024, m.arenaCap / 1024,
                      m.arenaPeak / 1024);
        ui.label(buf);
        libgui_progress(ui.raw(), "", m.arenaCap ? (float)m.arenaUsed / (float)m.arenaCap : 0.0f);
    }

private:
    profview::FrameHistory m_hist;
};

// ── Plug-ins: what is attached, and the project's kits ──────────────────────
class PluginsView {
public:
    void draw(libgui::Ui& ui, const ToolContext& tc) {
        auto _c = ui.container(libgui::id("plugins"), tv::col(), libgui::Frame::none().clip());
        auto _s = ui.scroll_area("plugins_scroll");
        if (!tc.runtime) return;
        EngineRuntime& rt = *tc.runtime;
        const bool simulating = rt.simulating();

        ui.section("Running");
        const auto plugins = pluginsview::pluginRows(rt.plugins());
        char buf[96];
        std::snprintf(buf, sizeof buf, "%zu attached%s", plugins.size(), simulating ? "  ·  simulating" : "");
        ui.label_muted(buf);
        if (plugins.empty()) ui.label_muted("No plugins registered");
        for (const auto& p : plugins) {
            {
                auto _r = ui.container(libgui::id(("plugr" + p.name).c_str()), tv::row(), libgui::Frame::none());
                if (ui.button("Open").clicked) m_open = p.name;
                tv::spanRow(ui, libgui::id(("plug" + p.name).c_str()),
                            {{p.name, tv::kText}, {std::string("  ·  ") + (p.builtin ? "Built-in" : "Kit"), tv::kMuted}});
            }
            const auto details = pluginsview::pluginDetails(p.plugin, simulating);
            for (size_t i = 1; i < details.size(); ++i)   // [0] repeats the row above
                tv::spanRow(ui, libgui::id(("plugd" + p.name + std::to_string(i)).c_str()),
                            {{"      " + details[i], tv::kMuted}});
        }

        ui.section("Kits  ·  project manifest");
        ui.label_muted("Reusable C++ systems this project plugs in. They load at Play.");
        if (rt.project().kits.empty()) { ui.label_muted("No kits declared in project.json"); return; }
        for (const auto& r : pluginsview::kitRows(rt.project(), &rt.kits(), simulating)) {
            const std::string k = std::to_string(r.index);
            {
                auto _r = ui.container(libgui::id(("kit" + k).c_str()), tv::row(), libgui::Frame::none());
                bool en = r.enabled;
                if (ui.checkbox(r.name.c_str(), en).clicked) pluginsview::setKitEnabled(rt.project(), r.index, en);
                tv::spanRow(ui, libgui::id(("kits" + k).c_str()),
                            {{pluginsview::kitStateText(r.state),
                              r.state == pluginsview::KitState::Loaded ? pluginsview::kGreen
                              : pluginsview::kitStateIsError(r.state)  ? pluginsview::kRed
                                                                       : tv::kMuted}});
                if (r.canUnload && ui.button("Unload").clicked) rt.kitUnload(rt.project().kits[r.index].name);
                if (r.canLoad && ui.button("Load").clicked) rt.kitLoad(rt.project().kits[r.index].name);
            }
            tv::spanRow(ui, libgui::id(("kitp" + k).c_str()), {{"      " + r.path.string(), tv::kMuted}});
            if (!r.requiredKits.empty())
                tv::spanRow(ui, libgui::id(("kitq" + k).c_str()), {{"      requires: " + r.requiredKits, tv::kMuted}});
            if (!r.error.empty()) tv::spanRow(ui, libgui::id(("kite" + k).c_str()), {{"      " + r.error, pluginsview::kRed}});
        }
        if (simulating) ui.label_muted("Enable/disable applies on the next Play.");
    }
    // The plugin whose Open was pressed, once; empty when none.
    std::string takeOpen() { std::string n; n.swap(m_open); return n; }

private:
    std::string m_open;
};

// ── Keyboard Shortcuts (Help): every command and its keys ───────────────────
// The editor's own map, overrides included, as the menus spell it.
class ShortcutsView {
public:
    void draw(libgui::Ui& ui, const shortcuts::ShortcutMap& keys) {
        auto _c = ui.container(libgui::id("shortcuts"), tv::col(), libgui::Frame::none().clip());
        auto _s = ui.scroll_area("shortcuts_scroll");
        ui.label_muted("Every command, with the keys that run it. Text fields keep their own keys.");
        for (const auto& c : keys.commands()) {
            const std::string chord = keys.spell(c.id);
            tv::spanRow(ui, libgui::id(("sc:" + std::string(c.id)).c_str()),
                        {{c.label, tv::kText}, {chord.empty() ? "   (no keys)" : "   " + chord, tv::kMuted}});
        }
    }
};

// ── Input Bindings: the project's input.json ────────────────────────────────
class InputBindingsView {
public:
    void draw(libgui::Ui& ui, const ToolContext& tc) {
        using libgui::fit; using libgui::fixed; using libgui::Layout;
        auto _c = ui.container(libgui::id("bindings"), tv::col(), libgui::Frame::none().clip());
        if (!tc.runtime) return;
        EngineRuntime& rt = *tc.runtime;
        if (!m_tried) { m_doc.load(rt.project().projectRoot); m_tried = true; }
        if (!m_doc.loaded()) {
            ui.label_muted("no valid input.json in the project");
            if (ui.button("Retry").clicked) m_tried = false;
            return;
        }
        // A capture waiting takes the next key this window saw.
        if (m_doc.capturingAny() && tc.keys)
            for (const auto& k : *tc.keys)
                if (k.pressed && !k.repeat && m_doc.acceptCapturedKey(k.key)) break;
        {
            auto _r = ui.container(libgui::id("bind_bar"), tv::row(), libgui::Frame::none());
            if (ui.button("Save & Apply").clicked) m_doc.saveAndApply(rt.inputManager());
            if (ui.button("Revert").clicked) m_doc.revert();
            if (m_doc.dirty()) ui.label_muted("(unsaved changes)");
        }
        ui.separator();
        auto _s = ui.scroll_area("bind_scroll");
        for (size_t c = 0; c < m_doc.contextCount(); ++c) {
            ui.section(m_doc.contextName(c).c_str());
            for (size_t a = 0; a < m_doc.actionCount(c); ++a) {
                const std::string akey = std::to_string(c) + "." + std::to_string(a);
                tv::spanRow(ui, libgui::id(("act" + akey).c_str()),
                            {{m_doc.actionName(c, a), tv::kText}, {"   " + m_doc.actionType(c, a), tv::kMuted}});
                for (size_t b = 0; b < m_doc.bindingCount(c, a); ++b) {
                    const bindings::Slot slot{c, a, b};
                    const std::string bkey = akey + "." + std::to_string(b);
                    auto _r = ui.container(libgui::id(("bind" + bkey).c_str()), tv::row(), libgui::Frame::none());
                    std::string spec = m_doc.binding(slot);
                    {
                        auto _f = ui.container(libgui::id(("bf" + bkey).c_str()),
                                               Layout::row().width(fixed(180.0f)).height(fit()), libgui::Frame::none());
                        if (ui.text_input(("spec" + bkey).c_str(), spec, "key:...").changed) m_doc.setBinding(slot, spec);
                    }
                    const bool capturing = m_doc.capturing(slot);
                    if (libgui_button_keyed(ui.raw(), libgui::id(("cap" + bkey).c_str()),
                                            capturing ? "press a key..." : "cap")
                            .clicked) {
                        if (capturing) m_doc.cancelCapture(); else m_doc.beginCapture(slot);
                    }
                    if (libgui_button_keyed(ui.raw(), libgui::id(("del" + bkey).c_str()), "x").clicked) {
                        m_doc.removeBinding(slot);
                        break;
                    }
                }
                if (libgui_button_keyed(ui.raw(), libgui::id(("add" + akey).c_str()), "+ binding").clicked)
                    m_doc.addBinding(c, a);
            }
        }
    }

private:
    bindings::Document m_doc;
    bool m_tried = false;
};

// ── Project Settings: the input map's actions and axes ──────────────────────
class ProjectSettingsView {
public:
    void draw(libgui::Ui& ui, const ToolContext& tc) {
        using libgui::fit; using libgui::fixed; using libgui::grow; using libgui::Frame; using libgui::Layout;
        auto _c = ui.container(libgui::id("settings"), Layout::row().width(grow()).height(grow()).padding(8.0f).gap(8.0f),
                               Frame::none().clip());
        {
            auto _l = ui.container(libgui::id("settings_nav"), Layout::column().width(fixed(120.0f)).height(grow()),
                                   Frame::none());
            for (const auto& c : settingsCategories())
                if (ui.selectable(c.label, m_state.category == c.cat).clicked) m_state.category = c.cat;
        }
        auto _p = ui.container(libgui::id("settings_body"), Layout::column().width(grow()).height(grow()).gap(4.0f),
                               Frame::none());
        auto _s = ui.scroll_area("settings_scroll");
        auto note = [&](const char* title, const char* text) {
            ui.heading(title);
            ui.separator();
            ui.label_muted(text);
        };
        switch (m_state.category) {
        case SettingsCategory::General: note("General", "Project Name, version, default scene: coming soon."); return;
        case SettingsCategory::Physics: note("Physics", "Gravity, collision layers: coming soon."); return;
        case SettingsCategory::Audio: note("Audio", "Master volume, channels: coming soon."); return;
        case SettingsCategory::Rendering: note("Rendering", "Shadow quality, MSAA, LOD bias: coming soon."); return;
        case SettingsCategory::Scripting: note("Scripting", "LuaJIT settings, script root path: coming soon."); return;
        case SettingsCategory::Input: break;
        }

        // A capture waiting takes the next key this window saw (Escape cancels).
        if (m_state.capturing && tc.keys)
            for (const auto& k : *tc.keys)
                if (k.pressed && !k.repeat && acceptCapturedKey(m_state, k.key)) break;
        if (m_state.capturing) {
            auto _r = ui.container(libgui::id("capture_bar"), tv::row(), Frame::none());
            tv::spanRow(ui, libgui::id("capture_msg"), {{"Press any key to bind...  (Escape cancels)", tv::kAmber}});
            if (ui.button("Cancel").clicked) m_state.capturing = false;
        }

        auto& map = InputMap::get();
        ui.heading("Actions");
        ui.separator();
        StringID removeAction{};
        for (auto& action : map.actions()) {
            const std::string k = "a" + std::to_string(action.id.id);
            auto _r = ui.container(libgui::id(k.c_str()), tv::row(), Frame::none());
            {
                auto _n = ui.container(libgui::id((k + "n").c_str()), Layout::row().width(fixed(140.0f)).height(fit()),
                                       Frame::none());
                ui.label(action.name.c_str());
            }
            for (int ki = 0; ki < (int)action.keys.size(); ++ki)   // a click on a key removes it
                if (libgui_button_keyed(ui.raw(), libgui::id((k + "k" + std::to_string(ki)).c_str()),
                                        keyDisplayName(action.keys[ki]))
                        .clicked) {
                    map.removeActionKey(action.id, ki);
                    break;
                }
            if (libgui_button_keyed(ui.raw(), libgui::id((k + "+").c_str()), "+").clicked)
                beginCaptureActionKey(m_state, action.id);
            if (libgui_button_keyed(ui.raw(), libgui::id((k + "x").c_str()), "x").clicked) removeAction = action.id;
        }
        if (removeAction.id) map.removeAction(removeAction);
        {
            auto _r = ui.container(libgui::id("new_action"), tv::row(), Frame::none());
            tv::field(ui, "new_action_name", m_newAction, "Action name", 180.0f);
            if (ui.button("+ Add Action").clicked && !m_newAction.empty()) {
                map.addAction(m_newAction);
                m_newAction.clear();
            }
        }

        ui.heading("Axes");
        ui.separator();
        StringID removeAxis{};
        for (auto& axis : map.axes()) {
            const std::string k = "x" + std::to_string(axis.id.id);
            auto _r = ui.container(libgui::id(k.c_str()), tv::row(), Frame::none());
            {
                auto _n = ui.container(libgui::id((k + "n").c_str()), Layout::row().width(fixed(140.0f)).height(fit()),
                                       Frame::none());
                ui.label(axis.name.c_str());
            }
            const std::string pos = std::string("+ ") + keyDisplayName(axis.positive);
            const std::string neg = std::string("- ") + keyDisplayName(axis.negative);
            if (libgui_button_keyed(ui.raw(), libgui::id((k + "p").c_str()), pos.c_str()).clicked)
                beginCaptureAxisKey(m_state, axis.id, true);
            if (libgui_button_keyed(ui.raw(), libgui::id((k + "m").c_str()), neg.c_str()).clicked)
                beginCaptureAxisKey(m_state, axis.id, false);
            if (libgui_button_keyed(ui.raw(), libgui::id((k + "x").c_str()), "x").clicked) removeAxis = axis.id;
        }
        if (removeAxis.id) map.removeAxis(removeAxis);
        {
            auto _r = ui.container(libgui::id("new_axis"), tv::row(), Frame::none());
            tv::field(ui, "new_axis_name", m_newAxis, "Axis name", 180.0f);
            if (ui.button("+ Add Axis").clicked && !m_newAxis.empty()) {
                map.addAxis(m_newAxis);
                m_newAxis.clear();
            }
        }

        // Live values while playing, as the ImGui window shows them.
        ui.heading("Live Test");
        ui.separator();
        const bool playing = tc.session && tc.session->editor().simState == SimState::Playing;
        if (!playing) {
            ui.label_muted("Enter Play mode to test axis values live.");
            return;
        }
        char line[96];
        for (const auto& axis : map.axes()) {
            const float v = map.getAxis(axis.id);
            std::snprintf(line, sizeof line, "%-16s  %.2f", axis.name.c_str(), v);
            libgui_progress(ui.raw(), line, (v + 1.0f) * 0.5f);
        }
        for (const auto& action : map.actions()) {
            const bool down = map.isActionDown(action.id);
            std::snprintf(line, sizeof line, "%-16s  %s", action.name.c_str(), down ? "DOWN" : "up");
            tv::spanRow(ui, libgui::id(("live" + action.name).c_str()), {{line, down ? tv::kGood : tv::kMuted}});
        }
    }

private:
    ProjectSettingsState m_state;
    std::string m_newAction, m_newAxis;
};

// ── One script opened from Assets: a tab of its own ─────────────────────────
inline void drawCodeDoc(libgui::Ui& ui, const code::Doc& d) {
    auto _c = ui.container(libgui::id(("code" + d.path).c_str()), tv::col(), libgui::Frame::none().clip());
    std::string head = std::string(code::langName(d.lang)) + "   " + d.path;
    if (d.truncated) head += "   (truncated)";
    ui.label_muted(head.c_str());
    ui.separator();
    auto _s = ui.scroll_area(("codes" + d.path).c_str());
    for (size_t i = 0; i < d.lines.size(); ++i) {
        std::vector<tv::Span> spans;
        char ln[16];
        std::snprintf(ln, sizeof ln, "%4zu   ", i + 1);
        spans.push_back({ln, tv::kMuted});
        for (const auto& s : d.lines[i]) spans.push_back({s.text, s.col});
        tv::spanRow(ui, libgui::id((d.path + "#" + std::to_string(i)).c_str()), spans, 17.0f);
    }
}

}  // namespace edlg
