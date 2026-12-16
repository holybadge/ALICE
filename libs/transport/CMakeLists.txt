add_library(tagger_transport STATIC
    src/ndjson_rpc.cpp
)
target_include_directories(tagger_transport
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_transport PUBLIC cxx_std_20)
target_link_libraries(tagger_transport
    PUBLIC tagger_service
    PRIVATE ${TAGGER_JSONCPP_TARGET})

if(BUILD_TESTING)
  add_executable(tagger_ndjson_rpc_tests tests/ndjson_rpc_test.cpp)
  target_link_libraries(tagger_ndjson_rpc_tests PRIVATE tagger_transport)
  add_test(NAME tagger_ndjson_rpc_unit COMMAND tagger_ndjson_rpc_tests)

  add_executable(tagger_local_backend_integration_tests
      tests/local_backend_integration_test.cpp)
  target_include_directories(tagger_local_backend_integration_tests
      PRIVATE ${PROJECT_SOURCE_DIR}/libs/inference/tests)
  target_link_libraries(tagger_local_backend_integration_tests
      PRIVATE tagger_catalog ${TAGGER_JSONCPP_TARGET})
  add_test(NAME tagger_local_backend_integration
           COMMAND tagger_local_backend_integration_tests
                   $<TARGET_FILE:tagger_local_backend>
                   ${TAGGER_DESKTOP_ICON})
endif()
