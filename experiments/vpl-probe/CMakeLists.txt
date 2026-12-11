cmake_minimum_required(VERSION 3.24)
project(vpl_probe LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build Intel libvpl static dispatcher from a local clone (override via -DVPL_SOURCE_DIR=...)
set(VPL_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../_refs/libvpl" CACHE PATH "Path to intel/libvpl source tree")
if(NOT EXISTS "${VPL_SOURCE_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "libvpl not found at VPL_SOURCE_DIR='${VPL_SOURCE_DIR}'. Clone https://github.com/intel/libvpl (pinned ref ec718e8) or pass -DVPL_SOURCE_DIR=...")
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${VPL_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/libvpl")

add_executable(vpl_probe vpl_probe.cpp)
target_compile_definitions(vpl_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(vpl_probe PRIVATE /W3 /utf-8)
target_link_libraries(vpl_probe PRIVATE VPL d3d11 dxgi dxguid cfgmgr32 advapi32)

add_executable(vpl_probe_extra vpl_probe_extra.cpp)
target_compile_definitions(vpl_probe_extra PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(vpl_probe_extra PRIVATE /W3 /utf-8)
target_link_libraries(vpl_probe_extra PRIVATE VPL d3d11 dxgi dxguid cfgmgr32 advapi32 psapi)

add_executable(handle_check handle_check.cpp)
target_compile_definitions(handle_check PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(handle_check PRIVATE /W3 /utf-8)
target_link_libraries(handle_check PRIVATE VPL d3d11 dxgi dxguid cfgmgr32 advapi32 psapi)

add_executable(feature_matrix feature_matrix.cpp)
target_compile_definitions(feature_matrix PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(feature_matrix PRIVATE /W3 /utf-8)
target_link_libraries(feature_matrix PRIVATE VPL d3d11 dxgi dxguid cfgmgr32 advapi32 psapi)

add_executable(native_surface_probe native_surface_probe.cpp)
target_compile_definitions(native_surface_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(native_surface_probe PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(native_surface_probe PRIVATE VPL d3d11 dxgi dxguid)
