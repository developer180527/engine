---
status: plan
id: WO-058
title: A Vulkan CI lane — software driver plus validation layers, before the first backend commit
program: renderer
priority: P1
size: S
state: done
done: 2026-12-01
evidence: CI job vulkan (lavapipe + Khronos validation, every push) running rhi_vulkan_smoke, rhi_vulkan_misuse_caught and rhi_vulkan_misuse_is_red; locally on MoltenVK the copy check is red on a short copy and --expect-software is red on a GPU
depends: []
touches:
  - .github/workflows/ci.yml
  - modules/rhi/tests/vulkan_smoke.c
  - modules/rhi/tests/CMakeLists.txt
  - modules/rhi/info.md
source: DR-0012 (2026-10-05)
---
## Why
The Vulkan backend must be tested from its first commit, and CI runners have
no GPU. Mesa's lavapipe is a conformant software Vulkan driver, and with the
Khronos validation layers it turns API misuse into a red build.

## Done when
- [x] a Linux CI job installs lavapipe and the validation layers and runs a Vulkan test under them
- [x] any validation message fails the job, mutation-checked with a deliberately wrong call
- [x] the job is in the push subset, not only the full matrix

## Log
- 2026-12-01 — **Done.**
  - **The test, before there is a backend:** `modules/rhi/tests/vulkan_smoke.c`,
    plain C against the system's Vulkan headers (RHI-02 allows them: they are
    not the engine's). An instance with `VK_LAYER_KHRONOS_validation` and
    synchronisation validation, a debug messenger chained into instance
    creation so its messages count too, then real work: two host-visible
    buffers, a pattern copied by a command buffer on a queue, a fence, read
    back and compared. Any message of warning severity or above fails it.
  - **Also checked, because G2 depends on it:** the device offers what tier L
    needs of Vulkan, each by name (1.3, descriptor indexing's six features
    for bindless, buffer device address, timeline semaphores,
    synchronization2, dynamic rendering). A lane whose driver could not run
    the backend would be found now, not at G2. `--expect-software` fails
    unless the device is a CPU implementation, so the lane cannot quietly
    run on another driver.
  - **The mutation check runs every time**, as two tests: one deliberate
    mistake (a buffer alive at `vkDestroyDevice`) must be reported by name
    (`rhi_vulkan_misuse_caught`; red if the layer is not really running),
    and the same mistake must fail the strict run (`rhi_vulkan_misuse_is_red`,
    `WILL_FAIL`; red if messages stopped failing the test).
  - **CI:** job `vulkan` in `ci.yml`, on every push (not the nightly matrix),
    from a checkout without submodules: `mesa-vulkan-drivers`,
    `libvulkan-dev`, `vulkan-validationlayers`, the loader pointed at
    lavapipe's ICD alone, `-DRHI_VULKAN_TESTS=ON -DRHI_VULKAN_EXPECT_SOFTWARE=ON`,
    `ctest -L vulkan`.
  - **Verified locally only in part.** No Linux box or Docker daemon here,
    and the validation layer is not installed on this Mac. On MoltenVK the
    work, the tier-L checks (all present on an M4 Pro), a short copy (red:
    2 048 words wrong) and `--expect-software` (red on a GPU) were checked.
    The validation half is verified by the job's first run, which checks
    itself through the two misuse tests.
