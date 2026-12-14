cmake_minimum_required(VERSION 3.24)
project(obs-qsv-multiadapter VERSION 0.1.0 LANGUAGES C CXX)

# CMake can misdecode MSVC's UTF-8 localized /showIncludes prefix on Chinese
# Windows locales. Ninja then records zero header dependencies, allowing stale
# objects to link against changed public class layouts. Restore the UTF-8 prefix
# used by the compiler so Ninja's MSVC dependency scanner can match it.
if(MSVC AND CMAKE_GENERATOR STREQUAL "Ninja" AND
   CMAKE_CXX_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰")
  set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
endif()

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "obs-qsv-multiadapter currently supports Windows x64 only.")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_TESTS "Build standalone unit and hardware verification tests" ON)
option(OBS_QSV_MA_BACKEND_ONLY "Build only core VPL library and standalone tests without OBS plugin DLL" OFF)

# Pinned local defaults (override via -DOBS_SOURCE_DIR=..., -DOBS_LIB_DIR=..., -DVPL_SOURCE_DIR=...)
set(OBS_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/_refs/obs-studio" CACHE PATH "Path to obs-studio 33.0.3 source tree")
set(OBS_LIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/_sandbox/imports" CACHE PATH "Directory containing obs.lib for OBS 33.0.3")
set(VPL_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/_refs/libvpl" CACHE PATH "Path to intel/libvpl 2.x source tree")

if(NOT EXISTS "${VPL_SOURCE_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "libvpl not found at VPL_SOURCE_DIR='${VPL_SOURCE_DIR}'. Expected pinned intel/libvpl commit ec718e8ede859f16d29c3cdeba3a3025031bc83d.")
endif()

# Statically link Intel libvpl 2.x dispatcher
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS_SAVED "${BUILD_TESTS}")
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${VPL_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/libvpl" EXCLUDE_FROM_ALL)
set(BUILD_TESTS "${BUILD_TESTS_SAVED}" CACHE BOOL "Build standalone unit and hardware verification tests" FORCE)

# Core VPL runtime + encoder library (independent of libobs so unit & hardware tests can link directly)
add_library(qsv_ma_core STATIC
  src/vpl-runtime.hpp
  src/vpl-runtime.cpp
  src/vpl-encoder.hpp
  src/vpl-encoder.cpp
  src/staging-reader.hpp
  src/staging-reader.cpp
)
target_include_directories(qsv_ma_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${VPL_SOURCE_DIR}/api"
)
target_compile_definitions(qsv_ma_core PUBLIC
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  _CRT_SECURE_NO_WARNINGS
)
target_compile_options(qsv_ma_core PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(qsv_ma_core PUBLIC
  VPL
  d3d11
  dxgi
  dxguid
  cfgmgr32
  advapi32
)

# OBS 33 plugin DLL (required by default; pass -DOBS_QSV_MA_BACKEND_ONLY=ON to build core/tests only)
if(NOT OBS_QSV_MA_BACKEND_ONLY)
  if(NOT EXISTS "${OBS_SOURCE_DIR}/libobs/obs-module.h" OR NOT EXISTS "${OBS_LIB_DIR}/obs.lib")
    message(FATAL_ERROR
      "OBS 33 headers ('${OBS_SOURCE_DIR}/libobs/obs-module.h') or obs.lib ('${OBS_LIB_DIR}/obs.lib') not found. "
      "Pass -DOBS_SOURCE_DIR=... and -DOBS_LIB_DIR=..., or pass -DOBS_QSV_MA_BACKEND_ONLY=ON to build core/tests only.")
  endif()

  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/obsconfig.h"
    "#pragma once\n"
    "#define OBS_RELEASE_CANDIDATE 0\n"
    "#define OBS_BETA 0\n"
    "#define OBS_INSTALL_PREFIX \"\"\n"
    "#define OBS_DATA_PATH \"data\"\n"
  )

  set(QSV_MA_REVISION "local" CACHE STRING "Commit hash for a clean build")
  if(NOT QSV_MA_REVISION STREQUAL "local" AND NOT QSV_MA_REVISION MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Use a hexadecimal commit ID or local")
  endif()
  configure_file(src/version.rc.in generated/version.rc @ONLY)
  add_library(obs-qsv-multiadapter MODULE
    "${CMAKE_CURRENT_BINARY_DIR}/generated/version.rc"
    src/plugin-main.cpp
    src/obs-hevc-encoder.cpp
  )
  set_target_properties(obs-qsv-multiadapter PROPERTIES PREFIX "")
  target_include_directories(obs-qsv-multiadapter PRIVATE
    "${OBS_SOURCE_DIR}/libobs"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
  )
  target_compile_definitions(obs-qsv-multiadapter PRIVATE
    QSV_MA_VERSION="${PROJECT_VERSION}"
    QSV_MA_REVISION="${QSV_MA_REVISION}"
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
  )
  target_compile_options(obs-qsv-multiadapter PRIVATE /W4 /EHsc /utf-8)
  target_link_libraries(obs-qsv-multiadapter PRIVATE
    qsv_ma_core
    "${OBS_LIB_DIR}/obs.lib"
  )

  # Stage OBS 33 plugin package layout in build output:
  #   <build>/package/obs-qsv-multiadapter/obs-qsv-multiadapter.dll
  #   <build>/package/obs-qsv-multiadapter/data/locale/*.ini
  set(PLUGIN_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/package/obs-qsv-multiadapter")
  file(GLOB plugin_locales CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "data/locale/*.ini")
  foreach(locale IN LISTS plugin_locales)
    configure_file("${locale}" "${PLUGIN_STAGE_DIR}/${locale}" COPYONLY)
  endforeach()
  add_custom_command(TARGET obs-qsv-multiadapter POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUGIN_STAGE_DIR}/data/locale"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:obs-qsv-multiadapter>" "${PLUGIN_STAGE_DIR}/obs-qsv-multiadapter.dll"
    COMMENT "Staging OBS 33 plugin package to ${PLUGIN_STAGE_DIR}"
  )
else()
  message(STATUS "OBS_QSV_MA_BACKEND_ONLY=ON: skipping obs-qsv-multiadapter.dll target.")
endif()

if(BUILD_TESTS)
  enable_testing()
  find_package(Python3 COMPONENTS Interpreter QUIET)
  add_executable(qsv_ma_staging_tests tests/staging_delivery_tests.cpp)
  target_compile_options(qsv_ma_staging_tests PRIVATE /W4 /EHsc /utf-8)
  target_link_libraries(qsv_ma_staging_tests PRIVATE qsv_ma_core)
  add_executable(qsv_ma_handle_probe EXCLUDE_FROM_ALL experiments/vpl-probe/get_handle_probe.cpp)
  target_link_libraries(qsv_ma_handle_probe PRIVATE qsv_ma_core)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit_tests.cpp")
    add_executable(qsv_ma_unit_tests tests/unit_tests.cpp)
    target_compile_options(qsv_ma_unit_tests PRIVATE /W4 /EHsc /utf-8)
    target_link_libraries(qsv_ma_unit_tests PRIVATE qsv_ma_core)
    add_test(NAME qsv_ma_unit_tests COMMAND qsv_ma_unit_tests)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hw_matrix_tests.cpp")
    add_executable(qsv_ma_hw_tests tests/hw_matrix_tests.cpp)
    target_compile_options(qsv_ma_hw_tests PRIVATE /W4 /EHsc /utf-8)
    target_link_libraries(qsv_ma_hw_tests PRIVATE qsv_ma_core psapi)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/handle_diff_tool.cpp")
    add_executable(qsv_ma_handle_diff tests/integration/handle_diff_tool.cpp)
    target_compile_definitions(qsv_ma_handle_diff PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_compile_options(qsv_ma_handle_diff PRIVATE /W4 /EHsc /utf-8)
    target_link_libraries(qsv_ma_handle_diff PRIVATE ntdll)
  endif()

  if(Python3_Interpreter_FOUND AND Python3_VERSION VERSION_GREATER_EQUAL "3.10")
    add_test(NAME packaging_unit_tests
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_packaging.py")
    set_tests_properties(packaging_unit_tests PROPERTIES LABELS "unit;python")
  endif()

  if(Python3_Interpreter_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_portable_verifier.py")
    add_test(
      NAME portable_verifier_unit_tests
      COMMAND "${Python3_EXECUTABLE}" -B -O
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_portable_verifier.py"
    )
    set_tests_properties(portable_verifier_unit_tests PROPERTIES LABELS "unit;python")
  endif()

  if(NOT OBS_QSV_MA_BACKEND_ONLY AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/obs_host_test.cpp")
    add_executable(qsv_ma_obs_host_test tests/integration/obs_host_test.cpp)
    target_include_directories(qsv_ma_obs_host_test PRIVATE
      "${OBS_SOURCE_DIR}/libobs"
      "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )
    target_compile_definitions(qsv_ma_obs_host_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_compile_options(qsv_ma_obs_host_test PRIVATE /W4 /EHsc /utf-8)
    target_link_libraries(qsv_ma_obs_host_test PRIVATE "${OBS_LIB_DIR}/obs.lib")
  endif()
endif()
