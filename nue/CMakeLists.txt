# nue-bgfx on its own: the library with NUE's settings, and the tests of what NUE added.
#   cmake -S nue -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
#   cmake --build build && ctest --test-dir build --output-on-failure
# A project that uses the library adds the root folder of the repository, not this one.
cmake_minimum_required(VERSION 3.21)
project(nue_bgfx LANGUAGES C CXX)
option(NUE_BGFX_TESTS "Build the tests of <bgfx/nue_d3d.h>" ON)

set(BGFX_BUILD_TOOLS OFF CACHE BOOL "")
set(BGFX_BUILD_EXAMPLES OFF CACHE BOOL "")
set(BGFX_CUSTOM_TARGETS OFF CACHE BOOL "")
set(BGFX_INSTALL OFF CACHE BOOL "")
set(BGFX_CONFIG_RENDERER_WEBGPU OFF CACHE BOOL "")
set(BGFX_CONFIG_VIDEO OFF CACHE BOOL "")
add_subdirectory(.. bgfx_build)
foreach(t bimg_decode bimg_encode)
    if(TARGET ${t})
        set_target_properties(${t} PROPERTIES EXCLUDE_FROM_ALL ON)
    endif()
endforeach()

if(NUE_BGFX_TESTS)
    enable_testing()
    include(tests/tests.cmake)
endif()
