# A project that is not the engine and knows nothing of it: C only, and the
# installed rhi package is all it is given (CMAKE_PREFIX_PATH). If the library
# ever needed a header, a definition or a C++ runtime its package does not
# carry, this is where it shows.
cmake_minimum_required(VERSION 3.20)
project(rhi_consumer LANGUAGES C)
find_package(rhi 0.1 CONFIG REQUIRED)
add_executable(rhi_consumer main.c)
target_link_libraries(rhi_consumer PRIVATE rhi::rhi)
