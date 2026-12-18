find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(SQLite3 REQUIRED)
# CMake 4.3 renamed the imported target; older releases provide only the old name.
if(TARGET SQLite3::SQLite3)
  set(TAGGER_SQLITE_TARGET SQLite3::SQLite3)
else()
  set(TAGGER_SQLITE_TARGET SQLite::SQLite3)
endif()

find_package(jsoncpp CONFIG QUIET)
if(TARGET JsonCpp::JsonCpp)
  set(TAGGER_JSONCPP_TARGET JsonCpp::JsonCpp)
elseif(TARGET jsoncpp_lib)
  set(TAGGER_JSONCPP_TARGET jsoncpp_lib)
elseif(TARGET jsoncpp_static)
  set(TAGGER_JSONCPP_TARGET jsoncpp_static)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(JSONCPP REQUIRED IMPORTED_TARGET jsoncpp)
  set(TAGGER_JSONCPP_TARGET PkgConfig::JSONCPP)
endif()

find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs videoio)
message(STATUS "OpenCV version: ${OpenCV_VERSION}")
message(STATUS "OpenCV include dirs: ${OpenCV_INCLUDE_DIRS}")

if(TAGGER_ENABLE_VIPS_THUMBNAILS)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VIPS REQUIRED IMPORTED_TARGET vips)
endif()

# ONNX Runtime discovery: prefer explicit -DONNXRUNTIME_ROOT_DIR, then env vars,
# then official Linux SDK locations (SONAME libonnxruntime.so.1), and only then
# distro CMake package/system discovery (which may use an incompatible SONAME
# such as libonnxruntime.so.1.23 on Ubuntu/Debian).
if(NOT ONNXRUNTIME_ROOT_DIR)
  if(DEFINED ENV{ONNXRUNTIME_ROOT_DIR} AND NOT "$ENV{ONNXRUNTIME_ROOT_DIR}" STREQUAL "")
    set(ONNXRUNTIME_ROOT_DIR "$ENV{ONNXRUNTIME_ROOT_DIR}")
  elseif(DEFINED ENV{ORT_ROOT} AND NOT "$ENV{ORT_ROOT}" STREQUAL "")
    set(ONNXRUNTIME_ROOT_DIR "$ENV{ORT_ROOT}")
  elseif(DEFINED ENV{TAGGER_LINUX_ORT_ROOT} AND NOT "$ENV{TAGGER_LINUX_ORT_ROOT}" STREQUAL "")
    set(ONNXRUNTIME_ROOT_DIR "$ENV{TAGGER_LINUX_ORT_ROOT}")
  endif()
endif()

if(NOT ONNXRUNTIME_ROOT_DIR AND NOT WIN32)
  set(TAGGER_LINUX_ORT_CANDIDATES "")
  if(DEFINED ENV{HOME} AND EXISTS "$ENV{HOME}/.local/share/ALICE-deps")
    file(GLOB TAGGER_USER_ORT_DIRS LIST_DIRECTORIES true
         "$ENV{HOME}/.local/share/ALICE-deps/onnxruntime*")
    if(TAGGER_USER_ORT_DIRS)
      list(SORT TAGGER_USER_ORT_DIRS ORDER DESCENDING)
      list(APPEND TAGGER_LINUX_ORT_CANDIDATES ${TAGGER_USER_ORT_DIRS})
    endif()
  endif()
  list(APPEND TAGGER_LINUX_ORT_CANDIDATES "/opt/onnxruntime")
  foreach(TAGGER_ORT_CANDIDATE IN LISTS TAGGER_LINUX_ORT_CANDIDATES)
    if((EXISTS "${TAGGER_ORT_CANDIDATE}/include/onnxruntime_cxx_api.h" OR
        EXISTS "${TAGGER_ORT_CANDIDATE}/include/onnxruntime/onnxruntime_cxx_api.h") AND
       (EXISTS "${TAGGER_ORT_CANDIDATE}/lib/libonnxruntime.so.1" OR
        EXISTS "${TAGGER_ORT_CANDIDATE}/lib/libonnxruntime.so"))
      set(ONNXRUNTIME_ROOT_DIR "${TAGGER_ORT_CANDIDATE}")
      break()
    endif()
  endforeach()
endif()

set(TAGGER_ORT_DISCOVERED_ROOT "")
if(NOT ONNXRUNTIME_ROOT_DIR)
  find_package(onnxruntime CONFIG QUIET)
  foreach(TAGGER_ORT_TARGET IN ITEMS onnxruntime::onnxruntime ONNXRuntime::onnxruntime onnxruntime)
    if(NOT TAGGER_ORT_DISCOVERED_ROOT AND TARGET ${TAGGER_ORT_TARGET})
      get_target_property(TAGGER_ORT_TARGET_LIBRARY ${TAGGER_ORT_TARGET} IMPORTED_LOCATION)
      if(NOT TAGGER_ORT_TARGET_LIBRARY)
        get_target_property(TAGGER_ORT_TARGET_LIBRARY ${TAGGER_ORT_TARGET} IMPORTED_LOCATION_RELEASE)
      endif()
      if(NOT TAGGER_ORT_TARGET_LIBRARY)
        get_target_property(TAGGER_ORT_TARGET_LIBRARY ${TAGGER_ORT_TARGET} IMPORTED_LOCATION_RELWITHDEBINFO)
      endif()
      if(NOT TAGGER_ORT_TARGET_LIBRARY)
        get_target_property(TAGGER_ORT_TARGET_LIBRARY ${TAGGER_ORT_TARGET} IMPORTED_LOCATION_DEBUG)
      endif()
      get_target_property(TAGGER_ORT_TARGET_INCLUDES ${TAGGER_ORT_TARGET} INTERFACE_INCLUDE_DIRECTORIES)
      if(TAGGER_ORT_TARGET_LIBRARY AND EXISTS "${TAGGER_ORT_TARGET_LIBRARY}")
        get_filename_component(TAGGER_ORT_DISCOVERED_ROOT "${TAGGER_ORT_TARGET_LIBRARY}" DIRECTORY)
        get_filename_component(TAGGER_ORT_DISCOVERED_ROOT "${TAGGER_ORT_DISCOVERED_ROOT}" DIRECTORY)
        get_filename_component(TAGGER_ORT_DISCOVERED_LIB_DIR "${TAGGER_ORT_TARGET_LIBRARY}" DIRECTORY)
        set(TAGGER_ORT_DISCOVERED_INCLUDE "${TAGGER_ORT_TARGET_INCLUDES}")
        set(TAGGER_ORT_DISCOVERED_LIBRARY "${TAGGER_ORT_TARGET_LIBRARY}")
      endif()
    endif()
  endforeach()
  if(NOT TAGGER_ORT_DISCOVERED_ROOT)
    find_path(TAGGER_ORT_DISCOVERED_INCLUDE onnxruntime_cxx_api.h
              PATH_SUFFIXES include include/onnxruntime)
    find_library(TAGGER_ORT_DISCOVERED_LIBRARY NAMES onnxruntime libonnxruntime
                 PATH_SUFFIXES lib lib64)
    if(TAGGER_ORT_DISCOVERED_INCLUDE AND TAGGER_ORT_DISCOVERED_LIBRARY)
      get_filename_component(TAGGER_ORT_DISCOVERED_LIB_DIR "${TAGGER_ORT_DISCOVERED_LIBRARY}" DIRECTORY)
      get_filename_component(TAGGER_ORT_DISCOVERED_ROOT "${TAGGER_ORT_DISCOVERED_LIBRARY}" DIRECTORY)
      get_filename_component(TAGGER_ORT_DISCOVERED_ROOT "${TAGGER_ORT_DISCOVERED_ROOT}" DIRECTORY)
    endif()
  endif()
endif()

if(NOT ONNXRUNTIME_ROOT_DIR)
  if(TAGGER_ORT_DISCOVERED_ROOT)
    set(ONNXRUNTIME_ROOT_DIR "${TAGGER_ORT_DISCOVERED_ROOT}")
  elseif(WIN32)
    set(ONNXRUNTIME_ROOT_DIR "${PROJECT_SOURCE_DIR}/.ci/onnxruntime-windows")
  else()
    set(ONNXRUNTIME_ROOT_DIR "/opt/onnxruntime")
  endif()
endif()
set(ONNXRUNTIME_ROOT_DIR "${ONNXRUNTIME_ROOT_DIR}" CACHE PATH
    "ONNX Runtime root directory")

if(TAGGER_ORT_DISCOVERED_INCLUDE AND TAGGER_ORT_DISCOVERED_LIBRARY)
  set(ONNXRUNTIME_INCLUDE_DIRS "${TAGGER_ORT_DISCOVERED_INCLUDE}" CACHE PATH
      "ONNX Runtime include directory")
else()
  set(ONNXRUNTIME_INCLUDE_DIRS "${ONNXRUNTIME_ROOT_DIR}/include" CACHE PATH
      "ONNX Runtime include directory")
endif()
if(NOT EXISTS "${ONNXRUNTIME_INCLUDE_DIRS}/onnxruntime_cxx_api.h" AND
   EXISTS "${ONNXRUNTIME_INCLUDE_DIRS}/onnxruntime/onnxruntime_cxx_api.h")
  set(ONNXRUNTIME_INCLUDE_DIRS "${ONNXRUNTIME_INCLUDE_DIRS}/onnxruntime")
endif()

if(TAGGER_ORT_DISCOVERED_LIB_DIR AND TAGGER_ORT_DISCOVERED_LIBRARY)
  set(ONNXRUNTIME_LIB_DIR "${TAGGER_ORT_DISCOVERED_LIB_DIR}" CACHE PATH
      "ONNX Runtime library directory")
else()
  set(ONNXRUNTIME_LIB_DIR "${ONNXRUNTIME_ROOT_DIR}/lib" CACHE PATH
      "ONNX Runtime library directory")
endif()

if(WIN32)
  set(ONNXRUNTIME_LIBRARY "${ONNXRUNTIME_LIB_DIR}/onnxruntime.lib"
      CACHE FILEPATH "ONNX Runtime import library")
  set(ONNXRUNTIME_CUDA_PROVIDER
      "${ONNXRUNTIME_LIB_DIR}/onnxruntime_providers_cuda.dll")
else()
  if(TAGGER_ORT_DISCOVERED_LIBRARY)
    set(ONNXRUNTIME_LIBRARY "${TAGGER_ORT_DISCOVERED_LIBRARY}"
        CACHE FILEPATH "ONNX Runtime shared library")
  elseif(EXISTS "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so")
    set(ONNXRUNTIME_LIBRARY "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so"
        CACHE FILEPATH "ONNX Runtime shared library")
  else()
    set(ONNXRUNTIME_LIBRARY "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so.1"
        CACHE FILEPATH "ONNX Runtime shared library")
  endif()
  set(ONNXRUNTIME_CUDA_PROVIDER
      "${ONNXRUNTIME_LIB_DIR}/libonnxruntime_providers_cuda.so")
endif()
if(NOT EXISTS "${ONNXRUNTIME_LIBRARY}")
  message(FATAL_ERROR
      "ONNX Runtime library is unavailable: ${ONNXRUNTIME_LIBRARY}")
endif()
if(UNIX AND NOT APPLE AND ONNXRUNTIME_LIBRARY MATCHES "^/usr/lib.*/libonnxruntime\\.so\\.[0-9]+\\.[0-9]+")
  message(WARNING
      "Using distro ONNX Runtime (${ONNXRUNTIME_LIBRARY}) with a non-standard SONAME; "
      "desktop runtime CUDA switching requires an official ONNX Runtime SDK providing libonnxruntime.so.1 "
      "(e.g. under /opt/onnxruntime or -DONNXRUNTIME_ROOT_DIR=...).")
endif()

if(WIN32)
  set(ONNXRUNTIME_RUNTIME "${ONNXRUNTIME_LIB_DIR}/onnxruntime.dll")
  set(ONNXRUNTIME_SHARED_PROVIDER
      "${ONNXRUNTIME_LIB_DIR}/onnxruntime_providers_shared.dll")
  if(NOT EXISTS "${ONNXRUNTIME_RUNTIME}")
    message(FATAL_ERROR
        "ONNX Runtime DLL is unavailable: ${ONNXRUNTIME_RUNTIME}")
  endif()

  set(TAGGER_WINDOWS_ML_AVAILABLE OFF)
  set(WINDOWS_ML_LIBRARY
      "${ONNXRUNTIME_LIB_DIR}/Microsoft.Windows.AI.MachineLearning.lib")
  set(WINDOWS_ML_RUNTIME
      "${ONNXRUNTIME_LIB_DIR}/Microsoft.Windows.AI.MachineLearning.dll")
  set(WINDOWS_ML_DIRECTML_RUNTIME
      "${ONNXRUNTIME_LIB_DIR}/DirectML.dll")
  if(TAGGER_ENABLE_WINDOWS_ML AND
     EXISTS "${ONNXRUNTIME_INCLUDE_DIRS}/WinMLEpCatalog.h" AND
     EXISTS "${WINDOWS_ML_LIBRARY}" AND
     EXISTS "${WINDOWS_ML_RUNTIME}")
    set(TAGGER_WINDOWS_ML_AVAILABLE ON)
    message(STATUS "Windows ML enabled: ${WINDOWS_ML_LIBRARY}")
  endif()

  function(tagger_stage_onnxruntime_runtime target_name)
    file(GLOB TAGGER_WINDOWS_RUNTIME_DLLS CONFIGURE_DEPENDS
        "${ONNXRUNTIME_LIB_DIR}/*.dll")
    foreach(TAGGER_RUNTIME_DLL IN LISTS TAGGER_WINDOWS_RUNTIME_DLLS)
      add_custom_command(TARGET ${target_name} POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${TAGGER_RUNTIME_DLL}"
                  "$<TARGET_FILE_DIR:${target_name}>"
          VERBATIM)
    endforeach()
  endfunction()
else()
  set(TAGGER_WINDOWS_ML_AVAILABLE OFF)
endif()

# Optional standalone TensorRT support (never mixed with ORT TensorRT EP).
set(TAGGER_TENSORRT_AVAILABLE OFF)
if(TAGGER_ENABLE_STANDALONE_TENSORRT)
  find_package(CUDAToolkit QUIET)
  find_path(TENSORRT_INCLUDE_DIR NvInferRuntime.h)
  find_library(TENSORRT_LIBRARY nvinfer)
  if(TENSORRT_INCLUDE_DIR AND TENSORRT_LIBRARY AND CUDAToolkit_FOUND)
    set(TAGGER_TENSORRT_AVAILABLE ON)
    message(STATUS "Standalone TensorRT enabled: ${TENSORRT_LIBRARY}")
  endif()
endif()
