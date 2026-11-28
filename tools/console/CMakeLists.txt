if(NOT TARGET Cheryl::Engine OR NOT TARGET Cheryl::UI::RmlUi)
    message(FATAL_ERROR "Cheryl::Console requires Engine and RmlUi; enable CHERYL_BUILD_UI_RMLUI for the complete console")
endif()

add_library(${TARGET_LIB_MODULE_CONSOLE} ${CHERYL_LIBRARY_TYPE}
    src/registry.cpp src/parser.cpp src/session.cpp
    src/scenario.cpp src/scenario-parser.cpp src/setting.cpp
    src/model.cpp src/view.cpp src/console-output.cpp src/input.cpp
    src/command-buffer.cpp src/bindings.cpp src/button.cpp
    src/runtime/runner.cpp src/runtime/report.cpp src/runtime/io.cpp
    src/runtime/command.cpp src/runtime/diagnostics.cpp src/runtime/settings.cpp
    src/runtime/service.cpp src/runtime/live-scripts.cpp src/runtime/deferred-work.cpp)
add_library(Cheryl::Console ALIAS ${TARGET_LIB_MODULE_CONSOLE})
cheryl_register_public_component(${TARGET_LIB_MODULE_CONSOLE} FEATURE CHERYL_HAS_CONSOLE)
target_compile_features(${TARGET_LIB_MODULE_CONSOLE} PUBLIC cxx_std_23)
target_compile_definitions(${TARGET_LIB_MODULE_CONSOLE} PUBLIC
    CHERYL_HAS_LIVE_CONSOLE_SCRIPTS=1 CHERYL_HAS_DEFERRED_CONSOLE_WORK=1)
target_include_directories(${TARGET_LIB_MODULE_CONSOLE} PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(${TARGET_LIB_MODULE_CONSOLE} PUBLIC Cheryl::Engine Cheryl::UI::RmlUi)
set_target_properties(${TARGET_LIB_MODULE_CONSOLE} PROPERTIES
    VERSION "${VERSION_PROJECT_MODULE_CONSOLE}"
    OUTPUT_NAME "${OUTPUT_LIB_MODULE_CONSOLE}"
    ARCHIVE_OUTPUT_DIRECTORY "${CHERYL_BUILD_ROOT}")
cheryl_configure_library(${TARGET_LIB_MODULE_CONSOLE} CONSOLE)
if(CHERYL_BUILD_TESTS)
    add_executable(cheryl-live-scripts-tests
        "${CHERYL_REPOSITORY_ROOT}/projects/tests/console-live-scripts-tests.cpp")
    target_link_libraries(cheryl-live-scripts-tests PRIVATE Cheryl::Console)
    add_test(NAME console.live_scripts COMMAND cheryl-live-scripts-tests)
    add_executable(cheryl-deferred-work-tests
        "${CHERYL_REPOSITORY_ROOT}/projects/tests/console-deferred-work-tests.cpp")
    target_link_libraries(cheryl-deferred-work-tests PRIVATE Cheryl::Console)
    add_test(NAME console.deferred_work COMMAND cheryl-deferred-work-tests)
endif()
