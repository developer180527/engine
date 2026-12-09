#include "assetlib/texture_asset.h"
#include "assetlib/file_io.h"
#include "../io/mem_reader.h"
#include "assetlib/log.h"
#include <cstdio>
#include <cstring>

namespace assetlib {

bool saveTexture(const TextureAsset& tex, const std::filesystem::path& outPath) {
    FILE* f = std::fopen(outPath.string().c_str(), "wb");
    if (!f) return false;
    // Every write checked, the close too: a full disk returned true over a
    // truncated file (BUG-0200).
    bool ok = std::fwrite(&tex.header, sizeof(TextureHeader), 1, f) == 1;
    if (ok && !tex.pixels.empty())
        ok = std::fwrite(tex.pixels.data(), 1, tex.pixels.size(), f) == tex.pixels.size();
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}

bool loadTexture(TextureAsset& out, const std::filesystem::path& inPath) {
    std::vector<uint8_t> bytes;
    if (!readFile(inPath, bytes)) return false;
    return parseTexture(out, bytes.data(), bytes.size(), inPath.string().c_str());
}

bool parseTexture(TextureAsset& out, const void* data, size_t size, const char* name) {
    MemReader f(static_cast<const uint8_t*>(data), size);
    TextureHeader h;
    if (!f.pod(h) || h.magic != 0x54455820) return false;
    out.header = h;
    if (out.header.mipCount == 0) out.header.mipCount = 1;   // v1 pad byte

    // ── Colour space: forced legacy below v3, refused if unknown at v3+ ──────
    // A v2 writer zero-initialised these bytes, but "the pad happened to be zero"
    // is a property of one writer, not of the format — so anything older than v3
    // is legacy by version, not by content. At v3+ a value this build does not
    // know is refused like an unknown format id: guessing a colour space renders
    // a texture wrong with nothing in the log to say why.
    if (h.version < 3) {
        out.header.colourSpace = kTexColourLegacy;
    } else if (h.colourSpace >= kTexColourCount) {
        log(LogLevel::Warning, "TextureAsset", "%s: unknown colour space %u — refusing. "
                    "Cooked by a newer engine?",
                    name, (unsigned)h.colourSpace);
        return false;
    }

    // v1 / raw RGBA8: exact pixel size. v2 BC blocks + mips: the payload is
    // everything after the header — sized by seek, zero CPU parsing.
    size_t payload;
    if (h.version <= 1 || h.format == kTexRGBA8) {
        payload = (size_t)h.width * h.height * h.channels;
    } else {
        payload = f.remaining();
    }
    // An RGBA8 header that claims more pixels than the file holds is a
    // truncated file, refused before anything is allocated for it.
    if (payload > f.remaining()) return false;
    out.pixels.resize(payload);
    return f.read(out.pixels.data(), payload);
}

} // namespace assetlib
