/* Built against the INSTALLED rhi only (tests/install_consumer.cmake). */
#include <stdio.h>
#include <string.h>

#include <rhi/rhi.h>

int main(void) {
    if (rhi_version() != RHI_VERSION) {
        printf("rhi_consumer: header %u, library %u\n", (unsigned)RHI_VERSION, (unsigned)rhi_version());
        return 1;
    }
    if (strcmp(rhi_backend_name(RHI_BACKEND_VULKAN), "vulkan") != 0) return 1;
    printf("rhi_consumer: linked rhi %u.%u.%u from its installed package\n", RHI_VERSION_MAJOR, RHI_VERSION_MINOR,
           RHI_VERSION_PATCH);
    return 0;
}
