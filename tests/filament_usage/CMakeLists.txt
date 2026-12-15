# filament_usage unit tests target. FilamentUsage has no GUI dependency, so it is compiled
# straight into the test instead of linking libslic3r_gui.

get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)

add_executable(${_TEST_NAME}_tests
    ${_TEST_NAME}_tests_main.cpp
    ${CMAKE_SOURCE_DIR}/src/slic3r/GUI/FilamentUsage.cpp
)

target_link_libraries(${_TEST_NAME}_tests test_common libslic3r)
target_include_directories(${_TEST_NAME}_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)

set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

add_test(${_TEST_NAME}_tests ${_TEST_NAME}_tests "${CATCH_EXTRA_ARGS} exclude:[NotWorking]")
