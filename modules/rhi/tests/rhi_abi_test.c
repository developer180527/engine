/* rhi_abi_test — the C ABI, from C.
 *
 * What a release may not change without saying so: the header's version
 * agrees with the library's, every backend has its name and no unknown value
 * does, and rhi_backends_built keeps its count-then-fill contract. */
#include <stdio.h>
#include <string.h>

#include <rhi/rhi.h>

static int failures = 0;
#define CHECK(c, what)                                         \
    do {                                                       \
        if (c) printf("  ok    %s\n", what);                   \
        else { printf("  FAIL  %s\n", what); ++failures; }     \
    } while (0)

static int named(rhi_backend b, const char* want) {
    const char* got = rhi_backend_name(b);
    return got && strcmp(got, want) == 0;
}

int main(void) {
    rhi_backend out[4];
    uint32_t n, i, again;
    int untouched = 1;
    printf("rhi_abi_test\n");

    CHECK(rhi_version() == RHI_VERSION, "the library's version is the header's");
    CHECK(RHI_VERSION == RHI_MAKE_VERSION(RHI_VERSION_MAJOR, RHI_VERSION_MINOR, RHI_VERSION_PATCH) &&
              RHI_MAKE_VERSION(1, 2, 3) == 0x010203u,
          "versions pack as major.minor.patch, one byte each below major");

    CHECK(named(RHI_BACKEND_NONE, "none") && named(RHI_BACKEND_METAL, "metal") &&
              named(RHI_BACKEND_VULKAN, "vulkan"),
          "every backend has its name");
    CHECK(rhi_backend_name((rhi_backend)99) == NULL, "a value the library does not know has no name");

    n = rhi_backends_built(NULL, 0);
    for (i = 0; i < 4; ++i) out[i] = (rhi_backend)77;
    again = rhi_backends_built(out, 0);
    for (i = 0; i < 4; ++i) untouched &= out[i] == (rhi_backend)77;
    CHECK(again == n && untouched, "asking with no room returns the count and writes nothing");
    again = rhi_backends_built(out, 4);
    untouched = 1;
    for (i = 0; i < n && i < 4; ++i) untouched &= rhi_backend_name(out[i]) != NULL && out[i] != RHI_BACKEND_NONE;
    CHECK(again == n && untouched, "with room, it writes only real backends");
    /* G2 changes this line: the first backend built makes it 1. */
    CHECK(n == 0, "no backend is built yet (G2 adds the first)");

    printf("rhi_abi_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
