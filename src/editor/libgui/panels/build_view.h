#pragma once
// ── Build Game: engine_build in a window (WO-131) ───────────────────────────
// File > Build Game… opens this tab. Build runs engine_build as a separate
// process (the model, editor/panels/build_window/model.h); the editor keeps running,
// shows the tool's output as it comes, and reads its result file when it ends:
// the verdict, each stage, the warnings, and the package with Reveal. Stop
// ends the tool and everything it started. libgui only: the ImGui editor has
// no Build window (new editor tools are libgui's, DR-0045).
#include "editor/editor_icons.h"
#include "editor/libgui/panels/tool_views.h"
#include "editor/panels/asset_browser/actions.h"   // revealInFileManager
#include "editor/panels/build_window/model.h"

#include <libgui.hpp>

#include <filesystem>
#include <map>
#include <string>

namespace edlg {

class BuildView {
public:
    // Asked ten times a second while the editor idles (its reasons to draw):
    // true when the build printed something or ended, so a frame shows it.
    bool tick() {
        if (!m_job.running()) return false;
        const size_t before = m_job.lines().size();
        m_job.poll();
        return m_job.lines().size() != before || !m_job.running();
    }
    bool running() const { return m_job.running(); }
    const buildwin::Job& job() const { return m_job; }
    const buildwin::Targets& targets() const { return m_targets; }
    const std::string& platform() const { return m_platform; }
    // The engine_build to run. Default: the one beside the editor's executable.
    void setTool(const std::filesystem::path& tool) { m_tool = tool; }
    // Where a control was drawn last frame, by its label (the panel test clicks by these):
    // "platform:<id>", "channel:<name>", "Build", "Stop".
    bool rect(const std::string& key, LibguiRect& out) const {
        const auto it = m_rects.find(key);
        if (it == m_rects.end()) return false;
        out = it->second;
        return true;
    }

    void draw(libgui::Ui& ui, const ToolContext& tc) {
        using libgui::fit; using libgui::fixed; using libgui::grow; using libgui::Layout;
        auto _c = ui.container(libgui::id("build"), tv::col(), libgui::Frame::none().clip());
        m_rects.clear();
        if (!tc.runtime) return;
        const std::filesystem::path root = tc.runtime->project().projectRoot;
        if (root.empty()) {
            ui.label_muted("Open a project to build it.");
            return;
        }
        if (m_tool.empty()) {
            const auto dir = engine::os::executablePath().parent_path();
#if defined(_WIN32)
            m_tool = dir / "engine_build.exe";
#else
            m_tool = dir / "engine_build";
#endif
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(m_tool, ec)) {
            ui.label_muted(("engine_build is not beside the editor (" + m_tool.string() +
                            "): build the tools (ENGINE_BUILD_TOOLS=ON)").c_str());
            return;
        }
        if (!m_asked) {
            m_targets = buildwin::queryTargets(m_tool, root / ".cache" / "build" / "editor");
            m_asked = true;
            for (const auto& p : m_targets.platforms)
                if (p.buildable && m_platform.empty()) { m_platform = p.id; m_channel = p.defaultChannel; }
            m_dist = (root / "dist").string();
        }
        if (!m_targets.error.empty()) {
            tv::spanRow(ui, libgui::id("bw_err"), {{m_targets.error, tv::kBad}});
            if (ui.button("Retry").clicked) m_asked = false;
            return;
        }
        const bool busy = m_job.running();
        {
            auto _e = ui.enabled(!busy);
            ui.section("Platform");
            for (const auto& p : m_targets.platforms) {
                auto _p = ui.enabled(!busy && p.buildable);
                const std::string label = p.id + (p.buildable ? "   (min OS " + p.minOs + ")" : "   — " + p.whyNot);
                if (note("platform:" + p.id, ui.radio(label.c_str(), m_platform == p.id)).clicked && p.buildable) {
                    m_platform = p.id;
                    m_channel = p.defaultChannel;
                }
            }
            if (const buildwin::Platform* p = selected()) {
                ui.section("Channel");
                for (const auto& c : p->channels) {
                    auto _ch = ui.enabled(!busy && c.built);
                    const std::string label = c.name + (c.built ? "" : "   — not built yet");
                    if (note("channel:" + c.name, ui.radio(label.c_str(), m_channel == c.name)).clicked && c.built)
                        m_channel = c.name;
                }
            }
            ui.section("Output");
            {
                auto _r = ui.container(libgui::id("bw_out"), tv::row(), libgui::Frame::none());
                ui.label_muted("Folder");
                tv::field(ui, "bw_dist", m_dist, "<project>/dist", 360.0f);
            }
            ui.checkbox("Warnings fail the build (--strict)", m_strict);
        }
        {
            auto _r = ui.container(libgui::id("bw_go"), tv::row(), libgui::Frame::none());
            if (!busy) {
                auto _e = ui.enabled(!m_platform.empty());
                if (note("Build", ui.button_primary(ICON_FA_HAMMER "  Build")).clicked) start(root);
            } else if (note("Stop", ui.button(ICON_FA_STOP "  Stop")).clicked) {
                m_job.stop();
            }
            status(ui);
        }
        const buildwin::Outcome& o = m_job.outcome();
        if (!busy && o.state != buildwin::State::Idle && o.state != buildwin::State::Running) result(ui, o);

        ui.separator();
        output(ui);
    }

private:
    LibguiResponse note(const std::string& key, const LibguiResponse& r) {
        m_rects[key] = r.rect;
        return r;
    }

    const buildwin::Platform* selected() const {
        for (const auto& p : m_targets.platforms)
            if (p.id == m_platform) return &p;
        return nullptr;
    }

    void start(const std::filesystem::path& root) {
        buildwin::Request r;
        r.tool = m_tool;
        r.project = root;
        r.dist = m_dist.empty() ? std::filesystem::path() : std::filesystem::path(m_dist);
        r.platform = m_platform;
        r.channel = m_channel;
        r.strict = m_strict;
        std::string why;
        m_job.start(r, root / ".cache" / "build" / "editor", why);
        m_shown = 0;
    }

    void status(libgui::Ui& ui) {
        const buildwin::Outcome& o = m_job.outcome();
        edui::Color c = tv::kMuted;
        if (o.state == buildwin::State::Succeeded) c = tv::kGood;
        else if (o.state == buildwin::State::Failed || o.state == buildwin::State::Crashed) c = tv::kBad;
        else if (o.state == buildwin::State::Running || o.state == buildwin::State::Stopped) c = tv::kAmber;
        std::string s = buildwin::stateName(o.state);
        if (o.state == buildwin::State::Running) s += "…  " + (m_job.lines().empty() ? std::string() : m_job.lines().back());
        tv::spanRow(ui, libgui::id("bw_state"), {{s, c}});
    }

    void result(libgui::Ui& ui, const buildwin::Outcome& o) {
        if (!o.error.empty() && o.state != buildwin::State::Stopped)
            tv::spanRow(ui, libgui::id("bw_error"), {{o.error, tv::kBad}});
        for (size_t i = 0; i < o.stages.size(); ++i) {
            const std::string& s = o.stages[i];
            const bool skipped = s.find(" skipped") != std::string::npos;
            tv::spanRow(ui, libgui::id(("bw_stage" + std::to_string(i)).c_str()),
                        {{skipped ? "  -  " : "  " ICON_FA_CHECK "  ", skipped ? tv::kMuted : tv::kGood}, {s, tv::kText}});
        }
        for (size_t i = 0; i < o.warnings.size(); ++i)
            tv::spanRow(ui, libgui::id(("bw_warn" + std::to_string(i)).c_str()),
                        {{"  " ICON_FA_TRIANGLE_EXCLAMATION "  ", tv::kAmber}, {o.warnings[i], tv::kAmber}});
        if (!o.package.empty()) {
            auto _r = ui.container(libgui::id("bw_pkg"), tv::row(), libgui::Frame::none());
            tv::spanRow(ui, libgui::id("bw_pkgpath"), {{"Package  ", tv::kMuted}, {o.package, tv::kText}});
            auto _e = ui.enabled(ab::canReveal());
            if (ui.button(ab::revealLabel()).clicked) ab::revealInFileManager(o.package);
        }
    }

    // The tool's output, following the end. Only the last lines are rows: a
    // build prints thousands, and each row costs a frame something.
    void output(libgui::Ui& ui) {
        auto _s = ui.scroll_area("bw_lines");
        const auto& lines = m_job.lines();
        constexpr size_t kRows = 1500;
        const size_t from = lines.size() > kRows ? lines.size() - kRows : 0;
        uint64_t last = 0;
        for (size_t i = from; i < lines.size(); ++i) {
            last = libgui::id(("bw_l" + std::to_string(i)).c_str());
            const std::string& l = lines[i];
            const edui::Color c = l.find("WARNING") != std::string::npos ? tv::kAmber
                                : l.find("FAILED") != std::string::npos || l.find("error") != std::string::npos ? tv::kBad
                                : l.rfind("[engine_build] ──", 0) == 0 ? tv::kGood
                                : tv::kText;
            tv::spanRow(ui, last, {{l, c}}, 16.0f);
        }
        if (last && lines.size() != m_shown) ui.scroll_to(last);
        m_shown = lines.size();
    }

    buildwin::Job m_job;
    buildwin::Targets m_targets;
    std::filesystem::path m_tool;
    std::string m_platform, m_channel, m_dist;
    bool m_strict = false, m_asked = false;
    size_t m_shown = 0;
    std::map<std::string, LibguiRect> m_rects;
};

}  // namespace edlg
