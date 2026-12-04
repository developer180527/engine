#pragma once
// ── assetlib's log: through a hook the host sets (WO-117) ───────────────────
// assetlib is a standalone library and does not link the engine, so it cannot
// call the engine's logger. It printed instead, to stdout and stderr, and its
// messages reached neither the engine's log ring (the console, the crash
// report) nor its level filter. Now every message goes to one sink. The
// engine sets it at boot (engine::routeAssetLibLog, src/core/assetlib_log.h)
// to write into its own log, under the same tag, filtered by that tag's
// levels. With no sink set, the default prints as before: Debug and Info to
// stdout, Warning and Error to stderr, as "[Tag] message".
//
// The sink may be called from any thread (cooks run on a task graph), and
// must not call back into assetlib.
#include <cstdint>

namespace assetlib {

enum class LogLevel : uint8_t { Debug, Info, Warning, Error };

// `tag` is a string literal ("AssetLib", "DDC", "MeshAsset"...); `message` is
// one line, formatted, with no trailing newline.
using LogSink = void (*)(LogLevel level, const char* tag, const char* message);

// nullptr restores the default. Returns the sink it replaced.
LogSink setLogSink(LogSink sink);

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
void log(LogLevel level, const char* tag, const char* fmt, ...);

}  // namespace assetlib
