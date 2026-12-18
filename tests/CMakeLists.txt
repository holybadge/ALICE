find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME tagger_agent_cli_entrypoint
           COMMAND ${Python3_EXECUTABLE}
                   "${CMAKE_CURRENT_SOURCE_DIR}/test_cli_entrypoint.py"
                   $<TARGET_FILE:alice-gallery>)
  set_tests_properties(tagger_agent_cli_entrypoint PROPERTIES TIMEOUT 45)

  add_test(NAME tagger_regression_samples_python
           COMMAND ${Python3_EXECUTABLE} -m unittest tests/test_regression_samples.py)
  set_tests_properties(tagger_regression_samples_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_model_package_prepare_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_prepare_model_package.py)
  set_tests_properties(
      tagger_model_package_prepare_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_embedding_model_prepare_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_prepare_embedding_model.py)
  set_tests_properties(
      tagger_embedding_model_prepare_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_benchmark_support_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_benchmark_support.py)
  set_tests_properties(
      tagger_benchmark_support_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_benchmark_directory_import_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_benchmark_directory_import.py)
  set_tests_properties(
      tagger_benchmark_directory_import_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_linux_bundle_audit_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_linux_bundle_audit.py)
  set_tests_properties(
      tagger_linux_bundle_audit_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

  add_test(NAME tagger_linux_desktop_deb_audit_python
           COMMAND ${Python3_EXECUTABLE} -m unittest
                   tests/test_linux_desktop_deb_audit.py)
  set_tests_properties(
      tagger_linux_desktop_deb_audit_python
      PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()
