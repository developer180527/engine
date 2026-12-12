// win_test_init — every test on Windows says what it did and never waits for
// a click (WO-157).
//
// Two Windows behaviours turned a crash into a silent 120-second timeout on
// the CI legs (eng_user_data_dir_test and the editor's headless tests,
// "***Timeout", no output at all):
//
//   - stdout into a pipe is fully buffered, and MSVC has no line buffering:
//     a test killed at its timeout loses every line it printed;
//   - the debug CRT reports an assert, an abort() and an invalid-parameter
//     call in a modal dialog, and Windows reports a crash in one too. On a
//     runner nobody clicks it.
//
// So, before main: both streams unbuffered, the CRT's reports on stderr, and
// no dialog. A failure then ends the test at once, with its output and the
// CRT's message.
//
// And OutputDebugString onto stderr. The D3D12 debug layer (ENGINE_GPU_DEBUG)
// says why it refused a pipeline only there, and without a debugger attached
// that text went nowhere: bgfx's fatal "CreateGraphicsPipelineState FAILED
// 0x80070057" was all a CI log showed. OutputDebugString raises
// DBG_PRINTEXCEPTION_C whether or not a debugger listens, and a vectored
// handler sees it first; it is let through, so a debugger still gets it.
// Only the narrow form is printed: a wide message, unhandled, is raised again
// narrow, so each message prints once.
//
// Compiled into each test executable (the end of tests/CMakeLists.txt) rather
// than a library, so the linker cannot drop it as unreferenced.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>

namespace {
LONG CALLBACK debugStringToStderr(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    if (r->ExceptionCode == DBG_PRINTEXCEPTION_C && r->NumberParameters >= 2) {
        const char* text = reinterpret_cast<const char*>(r->ExceptionInformation[1]);
        if (text) std::fprintf(stderr, "[debug] %s", text);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// An exception nothing caught ends in abort(), and the log said only "abort()
// has been called". Its message first: a std::filesystem::filesystem_error
// names the file, which is how a file the engine still holds open after
// shutdown shows (fs::remove_all at a test's end; POSIX deletes an open file,
// Windows refuses).
//
// The message names only the folder fs::remove_all was given, so the files
// Windows still refuses to delete are listed after it (the folder is going
// anyway). None refused: the folder itself is held (a handle on it, or some
// process's current directory).
void sayWhatIsHeld(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    std::error_code ec;
    int held = 0;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code rec;
        if (it->is_regular_file(rec) && !fs::remove(it->path(), rec) && rec) {
            std::fprintf(stderr, "  held: %s (%s)\n", it->path().string().c_str(), rec.message().c_str());
            ++held;
        }
    }
    if (!held) std::fprintf(stderr, "  no file inside is held: the folder itself is (current directory: %s)\n",
                            fs::current_path(ec).string().c_str());
}

[[noreturn]] void sayWhatEscaped() {
    if (const std::exception_ptr e = std::current_exception()) {
        try { std::rethrow_exception(e); }
        catch (const std::filesystem::filesystem_error& x) {
            std::fprintf(stderr, "uncaught exception: %s\n", x.what());
            if (!x.path1().empty()) sayWhatIsHeld(x.path1());
        }
        catch (const std::exception& x) { std::fprintf(stderr, "uncaught exception: %s\n", x.what()); }
        catch (...) { std::fprintf(stderr, "uncaught exception (not a std::exception)\n"); }
    }
    std::abort();
}

struct WinTestInit {
    WinTestInit() {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        // abort(): its message on stderr, no Watson report and no dialog.
        _set_abort_behavior(0, _CALL_REPORTFAULT);
        AddVectoredExceptionHandler(1, debugStringToStderr);
        std::set_terminate(sayWhatEscaped);
#ifdef _DEBUG   // the debug CRT's reports; in release these calls are no-ops
        const int kinds[] = {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT};
        for (const int kind : kinds) {
            _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
            _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
        }
#endif
    }
};
const WinTestInit g_winTestInit;
}   // namespace
#endif
