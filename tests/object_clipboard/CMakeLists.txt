add_executable(object_clipboard_tests
    object_clipboard_tests.cpp
    filament_mapping_tests.cpp
    infill_paste_tests.cpp
    palette_history_tests.cpp
    placement_tests.cpp
    plate_size_transfer_tests.cpp
)
target_link_libraries(object_clipboard_tests test_gui)
target_compile_definitions(object_clipboard_tests PRIVATE CLIPBOARD_TEST_RESOURCES_DIR="${CMAKE_SOURCE_DIR}/resources")
set_property(TARGET object_clipboard_tests PROPERTY FOLDER "tests")
if (WIN32)
    if (CMAKE_CONFIGURATION_TYPES)
        foreach (config IN LISTS CMAKE_CONFIGURATION_TYPES)
            bambustudio_copy_dlls(object_clipboard_tests "${config}" "" clipboard_test_dlls)
        endforeach ()
    else ()
        bambustudio_copy_dlls(object_clipboard_tests "${CMAKE_BUILD_TYPE}" "" clipboard_test_dlls)
    endif ()
endif ()
add_test(NAME object_clipboard_tests COMMAND object_clipboard_tests ${CATCH_EXTRA_ARGS})
