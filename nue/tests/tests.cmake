# Tests of <bgfx/nue_d3d.h>. Included by nue/CMakeLists.txt here, and by NUE from its own build; needs the target bgfx.
# Without a window, on Vulkan; skipped without a GPU. With VK_LAYER_PATH set to a folder with VK_LAYER_KHRONOS_validation they also fail on its errors.
# tests/d3d/test_<name>.cpp -> ctest name nue_d3d_<name>.
file(GLOB NUE_D3D_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/d3d/test_*.cpp")
foreach(src IN LISTS NUE_D3D_TEST_SOURCES)
    get_filename_component(name "${src}" NAME_WE)
    string(REGEX REPLACE "^test_" "" short "${name}")
    set(target nue_d3d_${short})
    add_executable(${target} "${src}")
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(${target} PRIVATE bgfx bx bimg)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES TIMEOUT 180)
endforeach()
