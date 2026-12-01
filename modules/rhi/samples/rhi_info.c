/* rhi_info — the first program to run against an installed RHI.
 *
 * Prints the header's and the library's versions (a mismatch is a header from
 * one release and a library from another) and the backends this library was
 * built with. Exits 1 on a version mismatch. Plain C: it is also the proof
 * that the C ABI needs no C++ toolchain. */
#include <stdio.h>

#include <rhi/rhi.h>

int main(void) {
    const uint32_t lib = rhi_version();
    rhi_backend built[8];
    const uint32_t n = rhi_backends_built(built, 8);
    uint32_t i;
    printf("rhi: header %u.%u.%u, library %u.%u.%u\n", RHI_VERSION_MAJOR, RHI_VERSION_MINOR, RHI_VERSION_PATCH,
           (unsigned)(lib >> 16), (unsigned)((lib >> 8) & 0xff), (unsigned)(lib & 0xff));
    printf("rhi: %u backend(s) built%s", (unsigned)n, n ? ":" : " (none yet: the first arrives with G2)");
    for (i = 0; i < n && i < 8; ++i) printf(" %s", rhi_backend_name(built[i]));
    printf("\n");
    if (lib != RHI_VERSION) {
        printf("rhi: the header and the library are from different releases\n");
        return 1;
    }
    return 0;
}
