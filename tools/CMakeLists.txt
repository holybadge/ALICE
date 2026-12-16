add_executable(tagger_model_registry_list model_registry_list.cpp)
target_link_libraries(tagger_model_registry_list PRIVATE tagger_inference)

add_executable(tagger_model_package_install model_package_install.cpp)
target_link_libraries(tagger_model_package_install PRIVATE tagger_inference)

add_executable(tagger_model_infer model_infer.cpp)
target_link_libraries(tagger_model_infer
    PRIVATE tagger_image_decoder_opencv tagger_inference_onnx)
if(WIN32)
  tagger_stage_onnxruntime_runtime(tagger_model_infer)
endif()
if(TAGGER_TENSORRT_AVAILABLE)
  target_compile_definitions(tagger_model_infer
      PRIVATE TAGGER_MODEL_INFER_TENSORRT)
  target_link_libraries(tagger_model_infer PRIVATE tagger_inference_tensorrt)
endif()

add_executable(tagger_model_compare model_compare.cpp)
target_link_libraries(tagger_model_compare
    PRIVATE tagger_image_decoder_opencv tagger_inference_onnx)
if(WIN32)
  tagger_stage_onnxruntime_runtime(tagger_model_compare)
endif()
if(TAGGER_TENSORRT_AVAILABLE)
  target_compile_definitions(tagger_model_compare
      PRIVATE TAGGER_MODEL_COMPARE_TENSORRT)
  target_link_libraries(tagger_model_compare PRIVATE tagger_inference_tensorrt)
endif()

install(TARGETS
    tagger_model_registry_list
    tagger_model_package_install
    tagger_model_infer
    tagger_model_compare
    DESTINATION bin
)

if(TAGGER_TENSORRT_AVAILABLE)
  add_executable(tagger_tensorrt_cache_publish tensorrt_cache_publish.cpp)
  target_link_libraries(tagger_tensorrt_cache_publish
      PRIVATE tagger_inference_tensorrt)
  install(TARGETS tagger_tensorrt_cache_publish DESTINATION bin)
endif()
