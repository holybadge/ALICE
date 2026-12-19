add_library(tagger_service STATIC
    src/aigc_metadata.cpp
    src/catalog_inference_execution.cpp
    src/catalog_loopback_adapter.cpp
    src/desktop_asset.cpp
    src/desktop_image_import.cpp
    src/directory_scan_worker.cpp
    src/image_color_analysis.cpp
    src/inference_execution.cpp
    src/inference_execution_service.cpp
    src/inference_worker_supervisor.cpp
    src/local_service.cpp
    src/local_service_collections.cpp
    src/local_service_embeddings.cpp
    src/local_service_media.cpp
    src/local_service_jobs.cpp
    src/local_service_query.cpp
    src/model_catalog_bootstrap.cpp
    src/source_pixel_format.cpp
    src/thumbnail_cache.cpp
    src/thumbnail_worker.cpp
)
target_include_directories(tagger_service
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_service PUBLIC cxx_std_20)
target_compile_definitions(tagger_service
    PRIVATE ALICE_APPLICATION_VERSION="${PROJECT_VERSION}")
target_link_libraries(tagger_service
    PUBLIC tagger_catalog ${TAGGER_JSONCPP_TARGET}
    PRIVATE OpenSSL::Crypto ZLIB::ZLIB)

if(TAGGER_ENABLE_VIPS_THUMBNAILS)
  add_library(tagger_thumbnail_cache_vips STATIC
      src/vips_thumbnail_cache.cpp
  )
  target_compile_features(tagger_thumbnail_cache_vips PUBLIC cxx_std_20)
  target_compile_definitions(tagger_thumbnail_cache_vips
      PUBLIC TAGGER_ENABLE_VIPS_THUMBNAILS=1)
  target_link_libraries(tagger_thumbnail_cache_vips
      PUBLIC tagger_service
      PRIVATE OpenSSL::Crypto PkgConfig::VIPS)
endif()

add_library(tagger_inference_worker_lib STATIC
    src/inference_worker.cpp
)
target_include_directories(tagger_inference_worker_lib
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_inference_worker_lib PUBLIC cxx_std_20)
target_link_libraries(tagger_inference_worker_lib
    PUBLIC tagger_service
    PRIVATE tagger_image_decoder_opencv tagger_inference_onnx ${TAGGER_JSONCPP_TARGET})
if(TAGGER_TENSORRT_AVAILABLE)
  target_compile_definitions(tagger_inference_worker_lib
      PRIVATE TAGGER_INFERENCE_WORKER_TENSORRT)
  target_link_libraries(tagger_inference_worker_lib
      PRIVATE tagger_inference_tensorrt)
endif()

add_library(tagger_duplicate_detection_worker STATIC
    src/duplicate_detection_worker.cpp
)
target_include_directories(tagger_duplicate_detection_worker
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_duplicate_detection_worker PUBLIC cxx_std_20)
target_link_libraries(tagger_duplicate_detection_worker
    PUBLIC tagger_service
    PRIVATE tagger_image_decoder_opencv OpenSSL::Crypto ${TAGGER_JSONCPP_TARGET})

add_library(tagger_model_install_worker STATIC
    src/model_install_worker.cpp
)
target_include_directories(tagger_model_install_worker
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_model_install_worker PUBLIC cxx_std_20)
target_link_libraries(tagger_model_install_worker
    PUBLIC tagger_service tagger_inference
    PRIVATE ${TAGGER_JSONCPP_TARGET})

if(BUILD_TESTING)
  add_executable(tagger_inference_execution_tests tests/inference_execution_test.cpp)
  target_link_libraries(tagger_inference_execution_tests PRIVATE tagger_service)
  add_test(NAME tagger_inference_execution_unit
           COMMAND tagger_inference_execution_tests)

  add_executable(tagger_catalog_loopback_adapter_tests
      tests/catalog_loopback_adapter_test.cpp)
  target_link_libraries(tagger_catalog_loopback_adapter_tests
      PRIVATE tagger_service ${TAGGER_SQLITE_TARGET})
  add_test(NAME tagger_catalog_loopback_adapter_unit
           COMMAND tagger_catalog_loopback_adapter_tests)

  add_executable(tagger_local_service_tests tests/local_service_test.cpp)
  target_link_libraries(tagger_local_service_tests PRIVATE tagger_service)
  add_test(NAME tagger_local_service_unit COMMAND tagger_local_service_tests)

  add_executable(tagger_aigc_metadata_tests tests/aigc_metadata_test.cpp)
  target_link_libraries(tagger_aigc_metadata_tests
      PRIVATE tagger_service ZLIB::ZLIB)
  add_test(NAME tagger_aigc_metadata_unit COMMAND tagger_aigc_metadata_tests)

  add_executable(tagger_local_service_embeddings_tests
      tests/local_service_embeddings_test.cpp)
  target_link_libraries(tagger_local_service_embeddings_tests
      PRIVATE tagger_service)
  add_test(NAME tagger_local_service_embeddings_unit
           COMMAND tagger_local_service_embeddings_tests)

  add_executable(tagger_source_pixel_format_tests tests/source_pixel_format_test.cpp)
  target_link_libraries(tagger_source_pixel_format_tests PRIVATE tagger_service)
  add_test(NAME tagger_source_pixel_format_unit
           COMMAND tagger_source_pixel_format_tests)

  add_executable(tagger_image_color_analysis_tests tests/image_color_analysis_test.cpp)
  target_link_libraries(tagger_image_color_analysis_tests PRIVATE tagger_service)
  add_test(NAME tagger_image_color_analysis_unit
           COMMAND tagger_image_color_analysis_tests)

  add_executable(tagger_model_catalog_bootstrap_tests
      tests/model_catalog_bootstrap_test.cpp)
  target_link_libraries(tagger_model_catalog_bootstrap_tests
      PRIVATE tagger_service)
  add_test(NAME tagger_model_catalog_bootstrap_unit
           COMMAND tagger_model_catalog_bootstrap_tests)

  add_executable(tagger_directory_scan_worker_tests
      tests/directory_scan_worker_test.cpp)
  target_link_libraries(tagger_directory_scan_worker_tests
      PRIVATE tagger_service tagger_image_decoder_opencv)
  add_test(NAME tagger_directory_scan_worker_unit
           COMMAND tagger_directory_scan_worker_tests
                   ${TAGGER_DIRECTORY_SCAN_FIXTURE})

  add_executable(tagger_thumbnail_worker_tests tests/thumbnail_worker_test.cpp)
  target_link_libraries(tagger_thumbnail_worker_tests
      PRIVATE tagger_service tagger_image_decoder_opencv)
  add_test(NAME tagger_thumbnail_worker_unit
           COMMAND tagger_thumbnail_worker_tests
                   ${TAGGER_DIRECTORY_SCAN_FIXTURE})

  if(TAGGER_ENABLE_VIPS_THUMBNAILS)
    add_executable(tagger_thumbnail_worker_vips_tests tests/thumbnail_worker_test.cpp)
    target_compile_definitions(tagger_thumbnail_worker_vips_tests
        PRIVATE TAGGER_TEST_VIPS_CACHE=1)
    target_link_libraries(tagger_thumbnail_worker_vips_tests
        PRIVATE tagger_thumbnail_cache_vips tagger_image_decoder_opencv)
    add_test(NAME tagger_thumbnail_worker_vips_unit
             COMMAND tagger_thumbnail_worker_vips_tests
                     ${TAGGER_DIRECTORY_SCAN_FIXTURE})
  endif()

  add_executable(tagger_duplicate_detection_worker_tests
      tests/duplicate_detection_worker_test.cpp)
  target_link_libraries(tagger_duplicate_detection_worker_tests
      PRIVATE tagger_duplicate_detection_worker tagger_image_decoder_opencv)
  add_test(NAME tagger_duplicate_detection_worker_unit
           COMMAND tagger_duplicate_detection_worker_tests
                   ${TAGGER_DIRECTORY_SCAN_FIXTURE})

  add_executable(tagger_model_install_worker_tests
      tests/model_install_worker_test.cpp)
  target_link_libraries(tagger_model_install_worker_tests
      PRIVATE tagger_model_install_worker)
  add_test(NAME tagger_model_install_worker_unit
           COMMAND tagger_model_install_worker_tests)

  add_executable(tagger_inference_worker_tests tests/inference_worker_test.cpp)
  target_include_directories(tagger_inference_worker_tests
      PRIVATE ${PROJECT_SOURCE_DIR}/libs/inference/tests)
  target_link_libraries(tagger_inference_worker_tests
      PRIVATE tagger_inference_worker_lib)
  if(WIN32)
    tagger_stage_onnxruntime_runtime(tagger_inference_worker_tests)
  endif()
  add_test(NAME tagger_inference_worker_unit
           COMMAND tagger_inference_worker_tests)

  add_executable(tagger_inference_worker_supervisor_tests
      tests/inference_worker_supervisor_test.cpp)
  target_link_libraries(tagger_inference_worker_supervisor_tests
      PRIVATE tagger_service)
  add_test(NAME tagger_inference_worker_supervisor_unit
           COMMAND tagger_inference_worker_supervisor_tests
                   $<TARGET_FILE:tagger_inference_worker>)
endif()
