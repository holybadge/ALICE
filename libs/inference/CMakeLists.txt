add_library(tagger_inference STATIC
    src/embedding_engine.cpp
    src/embedding_model_registry.cpp
    src/engine_registry.cpp
    src/image_header.cpp
    src/inference_contract.cpp
    src/inference_result.cpp
    src/inference_runtime.cpp
    src/model_registry.cpp
    src/prediction_postprocessor.cpp
    src/tag_vocabulary.cpp
    src/tensorrt_cache.cpp
    src/text_tokenizer.cpp
)
target_include_directories(tagger_inference
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_inference PUBLIC cxx_std_20)
target_link_libraries(tagger_inference
    PUBLIC ${TAGGER_JSONCPP_TARGET}
    PRIVATE tagger_core OpenSSL::Crypto)

add_library(tagger_inference_onnx STATIC
    src/onnx_embedding_engine.cpp
    src/onnx_engine.cpp
    src/onnx_runtime_loader.cpp
    src/windows_ml.cpp
)
target_include_directories(tagger_inference_onnx
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${ONNXRUNTIME_INCLUDE_DIRS})
target_compile_features(tagger_inference_onnx PUBLIC cxx_std_20)
target_link_libraries(tagger_inference_onnx
    PUBLIC tagger_inference)
if(UNIX AND NOT APPLE)
  # Load libonnxruntime.so.1 dynamically on Linux via dlopen/dlsym so ELF
  # binaries do not pin an exact ORT symbol version (e.g. VERS_1.22.0) that
  # rejects newer user-imported CUDA ONNX Runtime libraries (e.g. 1.23+, 1.27+).
  target_compile_definitions(tagger_inference_onnx
      PRIVATE ORT_API_MANUAL_INIT)
  target_link_libraries(tagger_inference_onnx
      PRIVATE ${CMAKE_DL_LIBS})
  if(NOT EXISTS "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so.1" AND
     EXISTS "${ONNXRUNTIME_LIBRARY}")
    target_compile_definitions(tagger_inference_onnx
        PRIVATE TAGGER_ONNXRUNTIME_FALLBACK_LIBRARY="${ONNXRUNTIME_LIBRARY}")
  endif()
else()
  target_link_libraries(tagger_inference_onnx
      PRIVATE "${ONNXRUNTIME_LIBRARY}")
endif()
if(TAGGER_WINDOWS_ML_AVAILABLE)
  target_compile_definitions(tagger_inference_onnx
      PUBLIC TAGGER_ENABLE_WINDOWS_ML=1)
  target_link_libraries(tagger_inference_onnx
      PRIVATE "${WINDOWS_ML_LIBRARY}" ole32)
endif()

add_library(tagger_image_decoder_opencv STATIC
    src/image_pipeline.cpp
    src/opencv_image_decoder.cpp
    src/opencv_image_preprocessor.cpp
    src/opencv_thumbnail_cache.cpp
)
target_include_directories(tagger_image_decoder_opencv
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${OpenCV_INCLUDE_DIRS})
target_compile_features(tagger_image_decoder_opencv PUBLIC cxx_std_20)
target_link_libraries(tagger_image_decoder_opencv
    PUBLIC
        tagger_inference
        tagger_service
        ${OpenCV_LIBS})

if(TAGGER_TENSORRT_AVAILABLE)
  add_library(tagger_inference_tensorrt STATIC
      src/tensorrt_engine.cpp
  )
  target_include_directories(tagger_inference_tensorrt
      PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
      PRIVATE ${TENSORRT_INCLUDE_DIR})
  target_compile_features(tagger_inference_tensorrt PUBLIC cxx_std_20)
  target_link_libraries(tagger_inference_tensorrt
      PUBLIC tagger_inference
      PRIVATE ${TENSORRT_LIBRARY} CUDA::cudart)
endif()

if(BUILD_TESTING)
  add_executable(tagger_embedding_engine_tests tests/embedding_engine_test.cpp)
  target_link_libraries(tagger_embedding_engine_tests PRIVATE tagger_inference)
  add_test(NAME tagger_embedding_engine_unit
           COMMAND tagger_embedding_engine_tests)

  add_executable(tagger_vocabulary_tests tests/tag_vocabulary_test.cpp)
  target_link_libraries(tagger_vocabulary_tests PRIVATE tagger_inference)
  add_test(NAME tagger_vocabulary_unit COMMAND tagger_vocabulary_tests)

  add_executable(tagger_postprocessor_tests tests/prediction_postprocessor_test.cpp)
  target_link_libraries(tagger_postprocessor_tests PRIVATE tagger_inference)
  add_test(NAME tagger_postprocessor_unit COMMAND tagger_postprocessor_tests)

  add_executable(tagger_inference_contract_tests tests/inference_contract_test.cpp)
  target_link_libraries(tagger_inference_contract_tests PRIVATE tagger_inference)
  add_test(NAME tagger_inference_contract_unit
           COMMAND tagger_inference_contract_tests)

  add_executable(tagger_engine_registry_tests tests/engine_registry_test.cpp)
  target_link_libraries(tagger_engine_registry_tests PRIVATE tagger_inference)
  add_test(NAME tagger_engine_registry_unit
           COMMAND tagger_engine_registry_tests)

  add_executable(tagger_inference_runtime_tests tests/inference_runtime_test.cpp)
  target_link_libraries(tagger_inference_runtime_tests PRIVATE tagger_inference)
  add_test(NAME tagger_inference_runtime_unit
           COMMAND tagger_inference_runtime_tests)

  add_executable(tagger_inference_result_tests tests/inference_result_test.cpp)
  target_link_libraries(tagger_inference_result_tests PRIVATE tagger_inference)
  add_test(NAME tagger_inference_result_unit
           COMMAND tagger_inference_result_tests)

  add_executable(tagger_model_registry_tests tests/model_registry_test.cpp)
  target_link_libraries(tagger_model_registry_tests PRIVATE tagger_inference)
  add_test(NAME tagger_model_registry_unit COMMAND tagger_model_registry_tests)

  add_executable(tagger_model_install_tests tests/model_install_test.cpp)
  target_link_libraries(tagger_model_install_tests
      PRIVATE tagger_inference tagger_core)
  add_test(NAME tagger_model_install_unit COMMAND tagger_model_install_tests)

  add_executable(tagger_tensorrt_cache_tests tests/tensorrt_cache_test.cpp)
  target_link_libraries(tagger_tensorrt_cache_tests PRIVATE tagger_inference)
  add_test(NAME tagger_tensorrt_cache_unit COMMAND tagger_tensorrt_cache_tests)

  add_executable(tagger_image_decoder_tests tests/image_decoder_test.cpp)
  target_link_libraries(tagger_image_decoder_tests
      PRIVATE tagger_image_decoder_opencv)
  add_test(NAME tagger_image_decoder_unit COMMAND tagger_image_decoder_tests)

  add_executable(tagger_image_pipeline_tests tests/image_pipeline_test.cpp)
  target_link_libraries(tagger_image_pipeline_tests
      PRIVATE tagger_image_decoder_opencv)
  add_test(NAME tagger_image_pipeline_unit COMMAND tagger_image_pipeline_tests)

  add_executable(tagger_embedding_runtime_tests tests/embedding_runtime_test.cpp)
  target_link_libraries(tagger_embedding_runtime_tests
      PRIVATE tagger_inference_onnx tagger_image_decoder_opencv tagger_core)
  if(WIN32)
    tagger_stage_onnxruntime_runtime(tagger_embedding_runtime_tests)
  endif()
  add_test(NAME tagger_embedding_runtime_unit COMMAND tagger_embedding_runtime_tests)

  if(TAGGER_TENSORRT_AVAILABLE)
    add_executable(tagger_tensorrt_registry_tests tests/tensorrt_registry_test.cpp)
    target_link_libraries(tagger_tensorrt_registry_tests
        PRIVATE tagger_inference_tensorrt)
    add_test(NAME tagger_tensorrt_registry_unit
             COMMAND tagger_tensorrt_registry_tests)
  endif()

  set(TAGGER_TENSORRT_TEST_PLAN "" CACHE FILEPATH
      "Optional TensorRT plan used by the standalone runtime integration test")
  if(TAGGER_TENSORRT_AVAILABLE AND EXISTS "${TAGGER_TENSORRT_TEST_PLAN}")
    add_executable(tagger_tensorrt_engine_tests tests/tensorrt_engine_test.cpp)
    target_link_libraries(tagger_tensorrt_engine_tests
        PRIVATE tagger_inference_tensorrt)
    add_test(NAME tagger_tensorrt_engine
             COMMAND tagger_tensorrt_engine_tests "${TAGGER_TENSORRT_TEST_PLAN}")
  endif()

  set(EVA02_MODEL_DIR
      "${PROJECT_SOURCE_DIR}/third_party/wd-eva02-large-tagger-v3")
  set(EVA02_TAGS_PATH "${EVA02_MODEL_DIR}/selected_tags.csv")
  set(EVA02_MODEL_PATH "${EVA02_MODEL_DIR}/model.onnx")
  if(EXISTS "${EVA02_TAGS_PATH}")
    add_test(NAME tagger_vocabulary_eva02
             COMMAND tagger_vocabulary_tests "${EVA02_TAGS_PATH}")
  endif()
  if(EXISTS "${EVA02_TAGS_PATH}" AND EXISTS "${EVA02_MODEL_PATH}")
    add_executable(tagger_onnx_engine_tests tests/onnx_engine_test.cpp)
    target_link_libraries(tagger_onnx_engine_tests
        PRIVATE tagger_inference_onnx)
    if(WIN32)
      tagger_stage_onnxruntime_runtime(tagger_onnx_engine_tests)
    endif()
    add_test(NAME tagger_onnx_engine_cpu
             COMMAND tagger_onnx_engine_tests "${EVA02_MODEL_PATH}" cpu)
    if(NOT EXISTS "${ONNXRUNTIME_CUDA_PROVIDER}")
      add_test(NAME tagger_onnx_engine_cuda_to_cpu_fallback
               COMMAND tagger_onnx_engine_tests "${EVA02_MODEL_PATH}" fallback)
    else()
      add_test(NAME tagger_onnx_engine_cuda
               COMMAND tagger_onnx_engine_tests "${EVA02_MODEL_PATH}" cuda)
    endif()
  endif()
endif()
