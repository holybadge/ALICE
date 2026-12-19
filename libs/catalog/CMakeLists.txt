foreach(version RANGE 1 10)
  set(schema_file "${CMAKE_CURRENT_SOURCE_DIR}/migrations/schema-v${version}.sql")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema_file}")
  file(READ "${schema_file}" schema_sql)
  # Hash the SQL in a checkout-independent form. Older builds hashed raw files,
  # so retain the exact CRLF variant as a compatibility digest, on every OS.
  string(REPLACE "\r\n" "\n" schema_sql "${schema_sql}")
  set(TAGGER_CATALOG_SCHEMA_V${version} "${schema_sql}")
  string(SHA256 TAGGER_CATALOG_SCHEMA_V${version}_SHA256 "${schema_sql}")
  string(REPLACE "\n" "\r\n" schema_crlf "${schema_sql}")
  string(SHA256 TAGGER_CATALOG_SCHEMA_V${version}_CRLF_SHA256 "${schema_crlf}")
endforeach()

configure_file(
    src/catalog_schema.cpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/catalog_schema.cpp
    @ONLY
)

add_library(tagger_catalog STATIC
    src/catalog_database.cpp
    src/catalog_collections.cpp
    src/catalog_images.cpp
    src/catalog_models_tags.cpp
    src/catalog_queries.cpp
    src/catalog_query_filter.cpp
    src/catalog_duplicates.cpp
    src/catalog_inference_jobs.cpp
    src/catalog_jobs.cpp
    src/catalog_embeddings.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/generated/catalog_schema.cpp
)
target_include_directories(tagger_catalog
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tagger_catalog PUBLIC cxx_std_20)
target_link_libraries(tagger_catalog
    PUBLIC tagger_core tagger_inference
    PRIVATE ${TAGGER_SQLITE_TARGET} ${TAGGER_JSONCPP_TARGET})

if(BUILD_TESTING)
  add_executable(tagger_catalog_database_tests tests/catalog_database_test.cpp)
  target_link_libraries(tagger_catalog_database_tests PRIVATE tagger_catalog)
  add_test(NAME tagger_catalog_database_unit
           COMMAND tagger_catalog_database_tests)

  add_executable(tagger_catalog_jobs_tests tests/catalog_jobs_test.cpp)
  target_link_libraries(tagger_catalog_jobs_tests PRIVATE tagger_catalog)
  add_test(NAME tagger_catalog_jobs_unit COMMAND tagger_catalog_jobs_tests)

  add_executable(tagger_catalog_duplicates_tests tests/catalog_duplicates_test.cpp)
  target_link_libraries(tagger_catalog_duplicates_tests PRIVATE tagger_catalog)
  add_test(NAME tagger_catalog_duplicates_unit
           COMMAND tagger_catalog_duplicates_tests)

  add_executable(tagger_catalog_embeddings_tests tests/catalog_embeddings_test.cpp)
  target_link_libraries(tagger_catalog_embeddings_tests PRIVATE tagger_catalog)
  add_test(NAME tagger_catalog_embeddings_unit
           COMMAND tagger_catalog_embeddings_tests)
endif()
