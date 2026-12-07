#pragma once
// ── Build Game model — engine_build as a child process, without a GUI ────────
// The editor builds a game the way CI does: by running engine_build, a separate
// tool, and reading its Add-on result file (WO-131, include/engine/addon_protocol.h).
// The editor never links the build: a build that crashes, hangs or eats memory
// is the tool's process, not the editor's, and Stop ends it and every process
// it started (cmake, the compilers, the cook).
//
//   Targets   what this machine can build, asked of the tool (--list-targets),
//             so the editor never reads the platform profiles itself.
//   Job       one build: started without waiting, its output read as it
//             grows, the result file read when it ends. The libgui Build
//             window draws it; editor_build_window_test drives it with a stub.
#include <engine/addon_protocol.h>

#include "core/os/os_system.h"

#include <json.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace buildwin {

namespace fs = std::filesystem;

// ── What this machine can build ──────────────────────────────────────────────
struct Channel {
    std::string name;
    bool built = false;
};
struct Platform {
    std::string id, whyNot, defaultChannel, minOs;
    bool buildable = false;
    std::vector<Channel> channels;
};
struct Targets {
    std::string host;
    std::vector<Platform> platforms;
    std::string error;   // why there are none
};

inline Targets parseTargets(const std::string& text) {
    Targets t;
    try {
        const auto j = nlohmann::json::parse(text);
        t.host = j.value("host", std::string());
        for (const auto& p : j.at("platforms")) {
            Platform pl;
            pl.id = p.value("id", std::string());
            pl.buildable = p.value("buildable", false);
            pl.whyNot = p.value("whyNot", std::string());
            pl.defaultChannel = p.value("defaultChannel", std::string("local"));
            pl.minOs = p.value("minOs", std::string());
            for (const auto& c : p.at("channels")) pl.channels.push_back({c.value("name", std::string()), c.value("built", false)});
            t.platforms.push_back(std::move(pl));
        }
    } catch (const std::exception& e) {
        t.platforms.clear();
        t.error = std::string("engine_build --list-targets gave no list: ") + e.what();
    }
    return t;
}

// Runs `tool --list-targets` (a second or less: it reads the profiles).
inline Targets queryTargets(const fs::path& tool, const fs::path& scratch) {
    std::error_code ec;
    fs::create_directories(scratch, ec);
    const fs::path log = scratch / "list-targets.json";
    const auto r = engine::os::runProcess(tool, {"--list-targets"}, log);
    std::ifstream f(log, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!r.started) return Targets{{}, {}, "cannot start " + tool.string() + ": " + r.error};
    if (!r.exited || r.exitCode != 0) return Targets{{}, {}, "engine_build --list-targets failed:\n" + text};
    return parseTargets(text);
}

// ── One build ────────────────────────────────────────────────────────────────
struct Request {
    fs::path tool;       // engine_build
    fs::path project;    // the project folder
    fs::path dist;       // empty: the tool's default, <project>/dist
    std::string platform, channel;
    bool strict = false;
};

// The command line, without the tool: what Build runs, and what the window
// shows so it can be run by hand.
inline std::vector<std::string> buildArgs(const Request& r, const fs::path& resultFile) {
    std::vector<std::string> a = {r.project.string(), "--addon-result=" + resultFile.string()};
    if (!r.dist.empty()) { a.push_back("--dist"); a.push_back(r.dist.string()); }
    if (!r.platform.empty()) { a.push_back("--platform"); a.push_back(r.platform); }
    if (!r.channel.empty()) { a.push_back("--channel"); a.push_back(r.channel); }
    if (r.strict) a.push_back("--strict");
    return a;
}

enum class State { Idle, Running, Succeeded, Failed, Crashed, Stopped };

inline const char* stateName(State s) {
    switch (s) {
        case State::Idle: return "idle";
        case State::Running: return "building";
        case State::Succeeded: return "built";
        case State::Failed: return "failed";
        case State::Crashed: return "the tool crashed";
        case State::Stopped: return "stopped";
    }
    return "?";
}

struct Outcome {
    State state = State::Idle;
    std::string error;                    // the result's ERROR, or why there is no result
    std::vector<std::string> stages;      // "pack ok: 2 pack(s) ..."
    std::vector<std::string> warnings;
    std::string app, package, dist;       // where the game is
    int exitCode = -1;                    // the tool's, when it exited
};

class Job {
public:
    Job() = default;
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    // The editor closing never leaves a build running.
    ~Job() {
        if (m_child.running()) {
            engine::os::stopProcessTree(m_child, true);
            engine::os::waitProcess(m_child);
        }
    }

    // Starts the build in `scratch` (its output log and result file live
    // there). False when it could not start; the editor keeps running either way.
    bool start(const Request& r, const fs::path& scratch, std::string& why) {
        if (m_child.running()) { why = "a build is already running"; return false; }
        std::error_code ec;
        fs::create_directories(scratch, ec);
        m_log = scratch / "build-output.log";
        m_result = scratch / "build-result.txt";
        fs::remove(m_result, ec);
        m_lines.clear();
        m_partial.clear();
        m_read = 0;
        m_out = {};
        m_stopAsked = false;
        m_command = r.tool.string();
        const auto args = buildArgs(r, m_result);
        for (const auto& a : args) m_command += " " + (a.find(' ') != std::string::npos ? "\"" + a + "\"" : a);
        engine::os::SpawnOptions opt;
        opt.outputLog = m_log;
        opt.cwd = r.project;
        if (!engine::os::spawnProcess(r.tool, args, opt, m_child, why)) {
            m_out.state = State::Failed;
            m_out.error = "could not start " + r.tool.string() + ": " + why;
            return false;
        }
        m_out.state = State::Running;
        return true;
    }

    // Once a frame: new output lines, and the outcome once the tool has ended.
    // Never blocks.
    void poll() {
        readOutput();
        if (!m_child.running()) return;
        engine::os::ProcessResult pr;
        if (!engine::os::pollProcess(m_child, pr)) {
            // A stop the tool ignored for 5 s is forced.
            if (m_stopAsked && std::chrono::steady_clock::now() - m_stopAt > std::chrono::seconds(5))
                engine::os::stopProcessTree(m_child, true);
            return;
        }
        readOutput();
        if (!m_partial.empty()) { m_lines.push_back(m_partial); m_partial.clear(); }
        finish(pr);
    }

    // Asks the tool and everything it started to end; forced 5 s later.
    void stop() {
        if (!m_child.running() || m_stopAsked) return;
        m_stopAsked = true;
        m_stopAt = std::chrono::steady_clock::now();
        engine::os::stopProcessTree(m_child, false);
    }

    bool running() const { return m_child.running(); }
    const std::vector<std::string>& lines() const { return m_lines; }
    const Outcome& outcome() const { return m_out; }
    const std::string& command() const { return m_command; }

private:
    void readOutput() {
        std::ifstream f(m_log, std::ios::binary);
        if (!f) return;
        f.seekg((std::streamoff)m_read);
        std::string chunk((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        m_read += chunk.size();
        for (char c : chunk) {
            if (c == '\n') {
                if (!m_partial.empty() && m_partial.back() == '\r') m_partial.pop_back();
                m_lines.push_back(std::move(m_partial));
                m_partial.clear();
            } else {
                m_partial += c;
            }
        }
        // A build prints a lot; the window keeps the last of it.
        constexpr size_t kKeep = 20000;
        if (m_lines.size() > kKeep) m_lines.erase(m_lines.begin(), m_lines.begin() + (long)(m_lines.size() - kKeep));
    }

    void finish(const engine::os::ProcessResult& pr) {
        m_out.exitCode = pr.exited ? pr.exitCode : -1;
        if (m_stopAsked) {
            m_out.state = State::Stopped;
            m_out.error = "stopped";
            return;
        }
        // The result file is the answer; the exit code only says whether there
        // is one to trust (addon_protocol.h rule 3).
        std::ifstream f(m_result, std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::string body, err;
        if (raw.empty() || !engine::addon::unframe(engine::addon::kResultMagic, raw, body, err)) {
            if (!pr.exited || !engine::addon::reachedVerdict(pr.exitCode)) {
                m_out.state = pr.exited ? State::Failed : State::Crashed;
                m_out.error = pr.exited ? exitText(pr.exitCode)
                                        : "the tool ended without a result (it crashed or was killed); its output "
                                          "above says how far it got";
            } else {
                m_out.state = State::Crashed;
                m_out.error = "the tool's result file is unreadable: " + (raw.empty() ? std::string("missing") : err);
            }
            return;
        }
        bool ok = false;
        size_t at = 0;
        while (at < body.size()) {
            const size_t nl = body.find('\n', at);
            const std::string line = body.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
            at = nl == std::string::npos ? body.size() : nl + 1;
            const size_t sp = line.find(' ');
            const std::string key = line.substr(0, sp);
            const std::string value = sp == std::string::npos ? "" : line.substr(sp + 1);
            if (key == "VERDICT") ok = value == "ok";
            else if (key == "ERROR") m_out.error = value;
            else if (key == "STAGE") m_out.stages.push_back(value);
            else if (key == "WARNING") m_out.warnings.push_back(value);
            else if (key == "APP") m_out.app = value;
            else if (key == "PACKAGE" && m_out.package.empty()) m_out.package = value;
            else if (key == "DIST") m_out.dist = value;
        }
        m_out.state = ok ? State::Succeeded : State::Failed;
    }

    static std::string exitText(int code) {
        switch (code) {
            case 2: return "the tool refused its command line (exit 2): see its output";
            case 3: return "the project is not there (exit 3)";
            case 4: return "the tool could not finish (exit 4): see its output";
            default: return "the tool ended with exit " + std::to_string(code) + " and no result";
        }
    }

    engine::os::Child m_child;
    fs::path m_log, m_result;
    uint64_t m_read = 0;
    std::string m_partial, m_command;
    std::vector<std::string> m_lines;
    Outcome m_out;
    bool m_stopAsked = false;
    std::chrono::steady_clock::time_point m_stopAt;
};

}  // namespace buildwin
