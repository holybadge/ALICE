add_executable(tagger_inference_worker
    main.cpp
)
if(WIN32)
  target_sources(tagger_inference_worker PRIVATE
      ${PROJECT_SOURCE_DIR}/apps/local-backend/windows.manifest)
endif()
target_link_libraries(tagger_inference_worker
    PRIVATE
        tagger_transport
        tagger_image_decoder_opencv
        tagger_inference_worker_lib
)
if(WIN32)
  tagger_stage_onnxruntime_runtime(tagger_inference_worker)
endif()

install(TARGETS tagger_inference_worker DESTINATION bin)
