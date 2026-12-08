/* rhi.h — the RHI's C ABI (DR-0012).
 *
 * The whole public surface of the library, in C, so a consumer needs no
 * matching C++ toolchain and no other header: this file includes only the
 * C standard library. Everything the RHI grows (devices, buffers, textures,
 * pipelines, command lists: docs/rhi/design-api.md) arrives here first.
 *
 * Today it is the module's shell, and says so: no backend is built yet
 * (G2; the backends are librhi's, WO-090), so rhi_backends_built() reports none.
 *
 * Versioning. RHI_VERSION is the version of THIS header; rhi_version() is
 * the version of the library linked. A consumer that compares the two finds
 * a header from one release linked against a library from another. */
#ifndef RHI_RHI_H
#define RHI_RHI_H

#include <stdint.h>

#define RHI_VERSION_MAJOR 0
#define RHI_VERSION_MINOR 1
#define RHI_VERSION_PATCH 0
#define RHI_MAKE_VERSION(major, minor, patch) \
    ((uint32_t)(((uint32_t)(major) << 16) | ((uint32_t)(minor) << 8) | (uint32_t)(patch)))
#define RHI_VERSION RHI_MAKE_VERSION(RHI_VERSION_MAJOR, RHI_VERSION_MINOR, RHI_VERSION_PATCH)

/* RHI_API marks the exported functions. A static library needs nothing; a
 * shared one (RHI_SHARED at build time) exports them, and its consumers see
 * RHI_SHARED from the installed package and import them. */
#if defined(RHI_SHARED)
#  if defined(_WIN32)
#    if defined(RHI_BUILDING)
#      define RHI_API __declspec(dllexport)
#    else
#      define RHI_API __declspec(dllimport)
#    endif
#  else
#    define RHI_API __attribute__((visibility("default")))
#  endif
#else
#  define RHI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The graphics APIs a device can be created on (design-api.md §4.7: chosen
 * at run time, from what was built and what the machine reports). Tier L
 * only; values are stable once released. */
typedef enum rhi_backend {
    RHI_BACKEND_NONE   = 0,
    RHI_BACKEND_METAL  = 1, /* Metal 4 */
    RHI_BACKEND_VULKAN = 2  /* Vulkan 1.3 with descriptor indexing */
} rhi_backend;

/* The linked library's version, packed as RHI_MAKE_VERSION. */
RHI_API uint32_t rhi_version(void);

/* A backend's name ("metal", "vulkan", "none"), or NULL for a value this
 * library does not know. Never allocates; the string is static. */
RHI_API const char* rhi_backend_name(rhi_backend backend);

/* The backends compiled into this library, in the fallback order device
 * creation will try them. Writes at most `capacity` of them to `out` (which
 * may be NULL when `capacity` is 0) and returns how many there are, so a
 * caller can ask for the count first. */
RHI_API uint32_t rhi_backends_built(rhi_backend* out, uint32_t capacity);

#ifdef __cplusplus
}
#endif

#endif /* RHI_RHI_H */
