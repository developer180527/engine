# Install a built rhi into a scratch prefix, then configure, build and run
# tests/consumer against that prefix alone. Run by ctest (rhi_install_consumer).
foreach(v RHI_BUILD_DIR RHI_CONSUMER_SRC RHI_WORK_DIR RHI_GENERATOR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "install_consumer.cmake: ${v} is not set")
    endif()
endforeach()
# The configuration the rhi tree was built in (empty for a single-config
# build with no CMAKE_BUILD_TYPE); the consumer is built in the same one, so
# the imported target has a location for it.
set(config_args "")
set(type_arg "")
if(RHI_CONFIG)
    set(config_args --config "${RHI_CONFIG}")
    set(type_arg "-DCMAKE_BUILD_TYPE=${RHI_CONFIG}")
endif()

set(prefix "${RHI_WORK_DIR}/prefix")
set(build  "${RHI_WORK_DIR}/build")
file(REMOVE_RECURSE "${prefix}" "${build}")

function(step what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "rhi_install_consumer: ${what} failed (${rc})\n${out}\n${err}")
    endif()
    message(STATUS "rhi_install_consumer: ${what}: ok")
endfunction()

step("install" ${CMAKE_COMMAND} --install "${RHI_BUILD_DIR}" --prefix "${prefix}" ${config_args})

# Only include/rhi/ may be installed as headers: src/ leaking into the
# package would let a consumer depend on internals.
file(GLOB_RECURSE headers RELATIVE "${prefix}" "${prefix}/include/*")
foreach(h ${headers})
    if(NOT h MATCHES "^include/rhi/")
        message(FATAL_ERROR "rhi_install_consumer: the package installs ${h}, outside include/rhi/")
    endif()
endforeach()
if(NOT EXISTS "${prefix}/include/rhi/rhi.h")
    message(FATAL_ERROR "rhi_install_consumer: include/rhi/rhi.h is not installed")
endif()

set(cc_arg "")
if(RHI_C_COMPILER)
    set(cc_arg "-DCMAKE_C_COMPILER=${RHI_C_COMPILER}")
endif()
step("configure the consumer" ${CMAKE_COMMAND} -S "${RHI_CONSUMER_SRC}" -B "${build}" -G "${RHI_GENERATOR}"
     "-DCMAKE_PREFIX_PATH=${prefix}" ${type_arg} ${cc_arg})
step("build the consumer" ${CMAKE_COMMAND} --build "${build}" ${config_args})

find_program(exe rhi_consumer PATHS "${build}" "${build}/${RHI_CONFIG}" NO_DEFAULT_PATH)
if(NOT exe)
    message(FATAL_ERROR "rhi_install_consumer: the consumer built, but no rhi_consumer binary was found")
endif()
# A shared rhi is found beside the prefix's lib/bin, not the build tree's.
set(ENV{LD_LIBRARY_PATH} "${prefix}/lib:${prefix}/lib64:$ENV{LD_LIBRARY_PATH}")
set(ENV{DYLD_LIBRARY_PATH} "${prefix}/lib:$ENV{DYLD_LIBRARY_PATH}")
set(ENV{PATH} "${prefix}/bin;$ENV{PATH}")
step("run the consumer" "${exe}")
