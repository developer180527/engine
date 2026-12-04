#include "core/assetlib_log.h"

#include <assetlib/log.h>

#include "core/logger.h"

namespace engine {
namespace {
elog::Level levelOf(assetlib::LogLevel l) {
    switch (l) {
        case assetlib::LogLevel::Debug:   return elog::Level::Debug;
        case assetlib::LogLevel::Info:    return elog::Level::Info;
        case assetlib::LogLevel::Warning: return elog::Level::Warning;
        case assetlib::LogLevel::Error:   return elog::Level::Error;
    }
    return elog::Level::Info;
}

void toEngineLog(assetlib::LogLevel level, const char* tag, const char* message) {
    // assetlib's tags are string literals, so the category may keep the pointer.
    elog::Category* c = elog::category(tag);
    const elog::Level l = levelOf(level);
    if (elog::enabled(c, l)) elog::write(c, l, "%s", message);
}
}  // namespace

void routeAssetLibLog() { assetlib::setLogSink(&toEngineLog); }

}  // namespace engine
