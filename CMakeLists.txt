cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

project(ALICE
    VERSION 0.2.3
    DESCRIPTION "AI-assisted Local Image Collection Explorer"
    LANGUAGES CXX
)

include(CTest)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Place all executables in the build root so CI and staging scripts stay path-stable.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

option(TAGGER_ENABLE_VIPS_THUMBNAILS
       "Build the optional libvips thumbnail cache" OFF)
option(TAGGER_ENABLE_STANDALONE_TENSORRT
       "Build optional standalone TensorRT support" ON)
option(TAGGER_ENABLE_WINDOWS_ML
       "Build Windows ML execution provider catalog and acceleration support" ON)

set(TAGGER_DESKTOP_ICON
    "${PROJECT_SOURCE_DIR}/apps/desktop/src-tauri/icons/icon.png")
set(TAGGER_DIRECTORY_SCAN_FIXTURE "${TAGGER_DESKTOP_ICON}")

include(cmake/Dependencies.cmake)
if(UNIX AND NOT APPLE AND ONNXRUNTIME_LIB_DIR)
  list(APPEND CMAKE_BUILD_RPATH "${ONNXRUNTIME_LIB_DIR}")
endif()

add_subdirectory(libs/core)
add_subdirectory(libs/inference)
add_subdirectory(libs/catalog)
add_subdirectory(libs/service)
add_subdirectory(libs/transport)
add_subdirectory(apps/local-backend)
add_subdirectory(apps/inference-worker)
add_subdirectory(tools)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH
      "Installation directory" FORCE)
endif()

message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Install prefix: ${CMAKE_INSTALL_PREFIX}")
message(STATUS "ONNX Runtime: ${ONNXRUNTIME_LIBRARY}")
message(STATUS "Windows ML: ${TAGGER_WINDOWS_ML_AVAILABLE}")
message(STATUS "Standalone TensorRT: ${TAGGER_TENSORRT_AVAILABLE}")
