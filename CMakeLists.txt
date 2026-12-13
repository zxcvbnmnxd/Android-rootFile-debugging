cmake_minimum_required(VERSION 3.24)
project(DnyManager VERSION 3.0.0 LANGUAGES CXX)

set(SLINT_STYLE material CACHE STRING "Slint widget style")
if(WIN32 AND NOT DEFINED Slint_DIR)
    list(APPEND CMAKE_PREFIX_PATH "$ENV{LOCALAPPDATA}/Programs/Slint-1.19.1")
endif()
find_package(Slint 1.19 CONFIG REQUIRED)

add_executable(dny native/src/main.cpp)
target_compile_features(dny PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(dny PRIVATE /utf-8 /bigobj)
endif()
target_link_libraries(dny PRIVATE Slint::Slint)
set_property(TARGET dny PROPERTY SLINT_BUNDLE_TRANSLATIONS "${CMAKE_CURRENT_SOURCE_DIR}/native/lang")
set_property(TARGET dny PROPERTY SLINT_EMBED_RESOURCES embed-files)
slint_target_sources(dny native/ui/app.slint EDITION 1.19)
if(WIN32)
    add_custom_command(TARGET dny POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:dny> $<TARGET_FILE_DIR:dny> COMMAND_EXPAND_LISTS)
endif()
enable_testing()
add_test(NAME smoke COMMAND dny --smoke-test)

option(DNY_TEST_UI "Test the UI with an isolated mock adb executable" OFF)
if(DNY_TEST_UI)
    add_executable(mock_adb native/tests/mock_adb.cpp)
    target_compile_features(mock_adb PRIVATE cxx_std_20)
    set_target_properties(mock_adb PROPERTIES OUTPUT_NAME adb
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fixtures/$<CONFIG>")
    add_test(NAME ui COMMAND dny --ui-test)
    set_tests_properties(ui PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:mock_adb>"
        ENVIRONMENT "DNY_EXPECT_FIXTURE=1" TIMEOUT 30)
endif()

if(APPLE)
    # The prebuilt SDK links @rpath/libslint_cpp.dylib without an LC_RPATH.
    find_library(DNY_SLINT_RUNTIME NAMES slint_cpp
        HINTS "${Slint_DIR}/../.." REQUIRED)
    target_link_options(dny PRIVATE "-Wl,-rpath,@loader_path")
    add_custom_command(TARGET dny POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${DNY_SLINT_RUNTIME}" "$<TARGET_FILE_DIR:dny>/libslint_cpp.dylib")
elseif(UNIX)
    set_target_properties(dny PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()
install(TARGETS dny RUNTIME DESTINATION .)
install(FILES LICENSE native/README.md DESTINATION .)
