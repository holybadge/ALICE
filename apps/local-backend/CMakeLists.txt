add_executable(alice-gallery
    main.cpp
    cli_runner.cpp
)
target_compile_definitions(alice-gallery PRIVATE ALICE_CLI_VERSION="${PROJECT_VERSION}")
if(WIN32)
  target_sources(alice-gallery PRIVATE windows.manifest)
endif()
target_link_libraries(alice-gallery
    PRIVATE
        tagger_transport
        tagger_image_decoder_opencv
        tagger_inference_onnx
        tagger_inference_worker_lib
        tagger_duplicate_detection_worker
        tagger_model_install_worker
)
if(TAGGER_ENABLE_VIPS_THUMBNAILS)
  target_link_libraries(alice-gallery
      PRIVATE tagger_thumbnail_cache_vips)
endif()
if(WIN32)
  tagger_stage_onnxruntime_runtime(alice-gallery)
endif()

install(TARGETS alice-gallery DESTINATION bin)

if(BUILD_TESTING)
  add_executable(tagger_agent_cli_tests
      cli_runner_test.cpp
      cli_runner.cpp
  )
  target_link_libraries(tagger_agent_cli_tests PRIVATE tagger_transport)
  add_test(NAME tagger_agent_cli_unit COMMAND tagger_agent_cli_tests)
endif()
