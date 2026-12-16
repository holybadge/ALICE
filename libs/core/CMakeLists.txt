add_library(tagger_core STATIC
    src/portable_path.cpp
    src/uuid.cpp
)
target_include_directories(tagger_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_core PUBLIC cxx_std_20)

if(BUILD_TESTING)
  add_executable(tagger_uuid_tests tests/uuid_test.cpp)
  target_link_libraries(tagger_uuid_tests PRIVATE tagger_core)
  add_test(NAME tagger_uuid_unit COMMAND tagger_uuid_tests)

  add_executable(tagger_portable_path_tests tests/portable_path_test.cpp)
  target_link_libraries(tagger_portable_path_tests PRIVATE tagger_core)
  add_test(NAME tagger_portable_path_unit COMMAND tagger_portable_path_tests)
endif()
