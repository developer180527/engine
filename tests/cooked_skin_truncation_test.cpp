// ── cooked_skin_truncation_test — every short archive is refused, never aborts ─
//
// Pins third_party/patches/ozz-animation__no-asserts-on-untrusted-archive-input.patch
// (BUG-0045). Upstream ozz's IArchive asserts, in debug builds only, that each
// read got all its bytes. So a short archive ABORTS a debug build inside
// `ar >> *sk`, before anim::GuardedStream's short-read check can run, and a
// release build carries on with uninitialised memory. The patch removes the
// read-side asserts, and the engine's guard refuses the result in both builds.
//
// fuzz_cooked_skin_test's regression seed no longer reaches that code: since
// mesh format v6 (BUG-0046), a blob whose digest doesn't match is refused before
// ozz sees a byte, and that seed's corruption no longer matches. A truncated
// archive with a MATCHING digest still reaches ozz: a cooker that wrote a short
// archive signs what it wrote. So this test makes exactly that input: a valid
// skeleton and clip archive cut at every length, each re-signed.
//
// Every length is tried, not a sample, because which ozz read comes up short
// (a tag, a u32 count, a float array) depends on where the cut falls. Without
// the patch's primitive-read hunk (OZZ_IO_PRIMITIVE_TYPE) a cut inside any
// 4-byte field aborts here in a debug build.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <assetlib/mesh_asset.h>

#include "animation/cooked_skin.h"
#include "animation/ozz_bridge.h"
#include "animation/skeleton.h"

#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>
#include <ozz/base/memory/unique_ptr.h>

static int g_failures = 0;
#define CHECK(c, msg) do { if (c) std::printf("  ok    %s\n", msg); \
    else { std::printf("  FAIL  %s\n", msg); ++g_failures; } } while (0)

namespace {

std::vector<uint8_t> drain(ozz::io::MemoryStream& ms) {
    const int size = ms.Tell();
    std::vector<uint8_t> out((size_t)(size > 0 ? size : 0));
    ms.Seek(0, ozz::io::Stream::kSet);
    if (!out.empty()) ms.Read(out.data(), out.size());
    return out;
}

Skeleton makeSkeleton(int boneCount) {
    Skeleton s;
    s.bones.resize((size_t)boneCount);
    for (int i = 0; i < boneCount; ++i) {
        s.bones[(size_t)i].name        = "b" + std::to_string(i);
        s.bones[(size_t)i].parentIndex = (i == 0) ? -1 : 0;
    }
    s.buildBoneMap();
    anim::buildOzzSkeleton(s);
    return s;
}

// Serialized as mesh_cooker.cpp does.
std::vector<uint8_t> skeletonBlobOf(const Skeleton& s) {
    ozz::io::MemoryStream ms;
    { ozz::io::OArchive a(&ms); a << *s.ozz; }
    return drain(ms);
}

// Keys on every track, so the archive carries float arrays as well as counts.
std::vector<uint8_t> clipBlobOf(const Skeleton& s) {
    ozz::animation::offline::RawAnimation raw;
    raw.duration = 1.0f;
    raw.tracks.resize((size_t)s.ozz->num_joints());
    for (auto& t : raw.tracks) {
        for (int k = 0; k < 3; ++k) {
            const float time = 0.5f * (float)k;
            t.translations.push_back({time, ozz::math::Float3(time, 0.0f, 1.0f)});
            t.rotations.push_back({time, ozz::math::Quaternion::identity()});
            t.scales.push_back({time, ozz::math::Float3::one()});
        }
    }
    ozz::animation::offline::AnimationBuilder builder;
    ozz::unique_ptr<ozz::animation::Animation> built = builder(raw);
    if (!built) return {};
    ozz::io::MemoryStream ms;
    { ozz::io::OArchive a(&ms); a << *built; }
    return drain(ms);
}

assetlib::MeshAsset assetWith(const Skeleton& s) {
    assetlib::MeshAsset asset;
    for (const Bone& b : s.bones) {
        assetlib::CookedBone cb{};
        std::snprintf(cb.name, sizeof(cb.name), "%s", b.name.c_str());
        cb.parentIndex = b.parentIndex;
        cb.bindRotation[3] = 1.0f;
        cb.bindScale[0] = cb.bindScale[1] = cb.bindScale[2] = 1.0f;
        for (int k = 0; k < 16; ++k) {
            cb.inverseBindMatrix[k] = (k % 5 == 0) ? 1.0f : 0.0f;
            cb.localBindMatrix[k]   = (k % 5 == 0) ? 1.0f : 0.0f;
        }
        asset.bones.push_back(cb);
    }
    return asset;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("cooked_skin_truncation_test: short archives with matching digests\n");

    const Skeleton src = makeSkeleton(12);
    if (!src.ozz) { std::printf("  FAIL  fixture skeleton\n"); return 1; }
    const std::vector<uint8_t> skelBlob = skeletonBlobOf(src);
    const std::vector<uint8_t> clipBlob = clipBlobOf(src);
    if (skelBlob.empty() || clipBlob.empty()) {
        std::printf("  FAIL  fixture archives\n");
        return 1;
    }
    std::printf("  note  skeleton archive %zu B, clip archive %zu B\n",
                skelBlob.size(), clipBlob.size());

    // The control: whole archives decode, or every refusal below means nothing.
    {
        assetlib::MeshAsset asset = assetWith(src);
        asset.skeletonBlob       = skelBlob;
        asset.skeletonBlobDigest = assetlib::blobDigest(skelBlob);
        assetlib::CookedClipBlob cc{};
        cc.blob       = clipBlob;
        cc.blobDigest = assetlib::blobDigest(clipBlob);
        asset.clips.push_back(std::move(cc));
        CHECK(anim::decodeCookedSkeleton(asset).ozz != nullptr,
              "the whole skeleton archive decodes");
        const std::vector<AnimClip> clips = anim::decodeCookedClips(asset);
        CHECK(clips.size() == 1 && clips[0].ozz, "the whole clip archive decodes");
    }

    // Skeleton: every length from 1 to size-1 (0 bytes is "no skeleton", a
    // different path). Each decode must come back without an ozz skeleton.
    {
        size_t accepted = 0;
        for (size_t len = 1; len < skelBlob.size(); ++len) {
            assetlib::MeshAsset asset = assetWith(src);
            asset.skeletonBlob.assign(skelBlob.begin(), skelBlob.begin() + (long)len);
            asset.skeletonBlobDigest = assetlib::blobDigest(asset.skeletonBlob);
            if (anim::decodeCookedSkeleton(asset).ozz) ++accepted;
        }
        std::printf("  note  %zu of %zu truncated skeletons accepted\n",
                    accepted, skelBlob.size() - 1);
        CHECK(accepted == 0, "every truncated skeleton archive is refused, none aborts");
    }

    // Clip: the same, through decodeCookedClips.
    {
        size_t accepted = 0;
        for (size_t len = 1; len < clipBlob.size(); ++len) {
            assetlib::MeshAsset asset = assetWith(src);
            assetlib::CookedClipBlob cc{};
            cc.blob.assign(clipBlob.begin(), clipBlob.begin() + (long)len);
            cc.blobDigest = assetlib::blobDigest(cc.blob);
            asset.clips.push_back(std::move(cc));
            for (const AnimClip& c : anim::decodeCookedClips(asset))
                if (c.ozz) ++accepted;
        }
        std::printf("  note  %zu of %zu truncated clips accepted\n",
                    accepted, clipBlob.size() - 1);
        CHECK(accepted == 0, "every truncated clip archive is refused, none aborts");
    }

    // A WHOLE archive whose names hold fewer NULs than there are joints. No read
    // comes up short, the digest matches (a cooker signs what it wrote), and
    // chars_count is not less than the joint count, so the patch's early
    // refusal does not fire. Skeleton::Load's bounded name walk must then leave
    // every joint naming text inside the archive's own names buffer: the chars
    // are the LAST region of ozz's allocation, so a pointer one past them is
    // past the block, and decodeCookedSkeleton compares every bone's name with
    // every joint's (std::string == char*, a strlen) right after loading.
    {
        const Skeleton three = makeSkeleton(3);   // names "b0\0b1\0b2\0"
        std::vector<uint8_t> blob = skeletonBlobOf(three);
        static const char kNames[] = {'b', '0', 0, 'b', '1', 0, 'b', '2', 0};
        size_t at = blob.size();
        for (size_t i = 0; i + sizeof kNames <= blob.size(); ++i)
            if (std::memcmp(blob.data() + i, kNames, sizeof kNames) == 0) { at = i; break; }
        CHECK(at < blob.size(), "the fixture's names are found in its archive");
        if (at < blob.size()) {
            blob[at + 2] = 'x';   // "b0xb1xb2\0": one name for three joints
            blob[at + 5] = 'x';
            assetlib::MeshAsset asset = assetWith(three);
            asset.skeletonBlob       = blob;
            asset.skeletonBlobDigest = assetlib::blobDigest(blob);
            const Skeleton got = anim::decodeCookedSkeleton(asset);
            bool inside = true;
            if (got.ozz) {
                // Every name lies within [first name, its terminating NUL]:
                // the names buffer ends at that NUL here, as the patch forces
                // the buffer's last byte to 0.
                const auto names = got.ozz->joint_names();
                const char* first = names.size() ? names[0] : nullptr;
                const char* end   = first ? first + std::strlen(first) : nullptr;
                for (size_t j = 0; j < names.size(); ++j)
                    inside &= names[j] >= first && names[j] <= end;
            }
            CHECK(inside, "names with fewer NULs than joints leave no joint naming memory past the names buffer");
        }
    }

    if (g_failures) {
        std::printf("\ncooked_skin_truncation_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\ncooked_skin_truncation_test: ALL PASS\n");
    return 0;
}
