# rhi's own tests. They link rhi::rhi and nothing else, so each one also proves
# the public header stands alone.
set(_rhi_warn $<$<C_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic -Werror>
              $<$<C_COMPILER_ID:MSVC>:/W4 /WX>)

# The C ABI from C: versions, names, the built-backend query's contract.
add_executable(rhi_abi_test rhi_abi_test.c)
target_link_libraries(rhi_abi_test PRIVATE rhi::rhi)
target_compile_options(rhi_abi_test PRIVATE ${_rhi_warn})
add_test(NAME rhi_abi_test COMMAND rhi_abi_test)

# The same header from C++: extern "C" linkage, stable enum values, and no
# warning at the strictest settings either language family offers.
add_executable(rhi_header_cxx_test rhi_header_cxx_test.cpp)
target_link_libraries(rhi_header_cxx_test PRIVATE rhi::rhi)
target_compile_options(rhi_header_cxx_test PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic -Werror>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>)
add_test(NAME rhi_header_cxx_test COMMAND rhi_header_cxx_test)

if(RHI_BUILD_SAMPLES)
    add_test(NAME rhi_info COMMAND rhi_info)
endif()

# Install this build into a scratch prefix and build a separate project
# against it with find_package(rhi): the way the engine, or anyone, consumes
# the library. Needs a configured, built tree, so it runs as a script.
add_test(NAME rhi_install_consumer
         COMMAND ${CMAKE_COMMAND}
                 -DRHI_BUILD_DIR=${PROJECT_BINARY_DIR}
                 -DRHI_CONSUMER_SRC=${CMAKE_CURRENT_SOURCE_DIR}/consumer
                 -DRHI_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install_consumer
                 -DRHI_CONFIG=$<CONFIG>
                 -DRHI_C_COMPILER=${CMAKE_C_COMPILER}
                 -DRHI_GENERATOR=${CMAKE_GENERATOR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/install_consumer.cmake)
set_tests_properties(rhi_install_consumer PROPERTIES TIMEOUT 300)

# ── The Vulkan lane (WO-058) ─────────────────────────────────────────────────
# Off by default: it needs a Vulkan loader and driver, and its point is the
# validation layer. CI's vulkan job turns it on with Mesa's lavapipe (a CPU
# Vulkan 1.3 driver) and the Khronos validation layer. Three tests, and the
# last two are the lane's mutation check on every run:
#   rhi_vulkan_smoke         real work under validation; any message is red
#   rhi_vulkan_misuse_caught one deliberate mistake, reported by name
#   rhi_vulkan_misuse_is_red the same mistake fails the strict run
option(RHI_VULKAN_TESTS "Build and run the Vulkan lane's tests (needs a Vulkan driver and the validation layer)" OFF)
option(RHI_VULKAN_EXPECT_SOFTWARE "The Vulkan lane fails unless the device is a CPU implementation (lavapipe)" OFF)
if(RHI_VULKAN_TESTS)
    find_package(Vulkan REQUIRED)
    add_executable(rhi_vulkan_smoke vulkan_smoke.c)
    target_link_libraries(rhi_vulkan_smoke PRIVATE Vulkan::Vulkan)
    target_compile_options(rhi_vulkan_smoke PRIVATE ${_rhi_warn})
    set(_vk_args --validation --require-tier-l)
    if(RHI_VULKAN_EXPECT_SOFTWARE)
        list(APPEND _vk_args --expect-software)
    endif()
    add_test(NAME rhi_vulkan_smoke COMMAND rhi_vulkan_smoke ${_vk_args})
    add_test(NAME rhi_vulkan_misuse_caught COMMAND rhi_vulkan_smoke ${_vk_args} --misuse --expect-report)
    add_test(NAME rhi_vulkan_misuse_is_red COMMAND rhi_vulkan_smoke ${_vk_args} --misuse)
    set_tests_properties(rhi_vulkan_misuse_is_red PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(rhi_vulkan_smoke rhi_vulkan_misuse_caught rhi_vulkan_misuse_is_red
                         PROPERTIES LABELS vulkan TIMEOUT 120)
endif()
