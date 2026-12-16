add_executable(opengl_utils_tests opengl_utils_tests.cpp)
target_include_directories(opengl_utils_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(opengl_utils_tests PRIVATE Catch2::Catch2)
set_property(TARGET opengl_utils_tests PROPERTY FOLDER "tests")

add_test(NAME opengl_utils_tests COMMAND opengl_utils_tests ${CATCH_EXTRA_ARGS})
