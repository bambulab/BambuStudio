# Filament default price tests, against the real BBL profiles.
# Links test_gui like fila_manager: libslic3r alone does not link on its own, as its log sink and SVG
# helpers call code that lives in libslic3r_gui.

get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)

add_executable(${_TEST_NAME}_tests
    ${_TEST_NAME}_tests.cpp
)

target_link_libraries(${_TEST_NAME}_tests test_gui)

set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

add_test(NAME ${_TEST_NAME}_tests COMMAND ${_TEST_NAME}_tests ${CATCH_EXTRA_ARGS})
