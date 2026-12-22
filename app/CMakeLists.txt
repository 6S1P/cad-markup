cmake_minimum_required(VERSION 3.21)
project(cadmarkup_app VERSION 0.2.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# The engine, linked directly (its tests are built in engine/ itself).
set(CADENGINE_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(../engine engine)

find_package(Qt6 REQUIRED COMPONENTS Widgets Concurrent Network HttpServer Svg)
find_package(OpenCASCADE REQUIRED)

add_executable(cadmarkup WIN32
  src/main.cpp
  src/appmodel.cpp
  src/bambu.cpp
  src/revision.cpp
  src/viewer.cpp
  src/viewer_markup.cpp
  src/markup.cpp
  src/theme.cpp
  src/panels.cpp
  src/editfeature.cpp
  src/dimensions.cpp
  src/mainwindow.cpp
  src/physics.cpp
  src/viewer_plate.cpp
  src/relay.cpp
  src/chatpanel.cpp
  src/chatsettings.cpp
  src/claudeprocess.cpp
  src/providerchats.cpp
  src/sheet.cpp
  src/stepcheck.cpp
  src/kicad.cpp
  src/updater.cpp
  src/sketchbook.cpp
  src/sketcheditor.cpp
  src/sketchtools.cpp
  src/commandbar.cpp
  src/featurelinks.cpp
  src/drawing.cpp
  app.qrc
  app.rc)
target_include_directories(cadmarkup SYSTEM PRIVATE ${OpenCASCADE_INCLUDE_DIR})
# The 3D view is OpenCascade's own viewer (AIS/V3d), so the app links the visualization toolkits.
target_link_libraries(cadmarkup PRIVATE cadengine Qt6::Widgets Qt6::Concurrent Qt6::Network Qt6::HttpServer Qt6::Svg
  TKernel TKMath TKG3d TKBRep TKTopAlgo TKService TKV3d TKOpenGl TKDESTL)
# Release builds pass the full version (0.2.0-dev.42) and the update channel (dev / stable).
set(CADMARKUP_BUILD_VERSION "${PROJECT_VERSION}" CACHE STRING "Version shown and used for updates")
set(CADMARKUP_CHANNEL "dev" CACHE STRING "Update channel: dev or stable")
target_compile_definitions(cadmarkup PRIVATE _USE_MATH_DEFINES CADMARKUP_VERSION="${CADMARKUP_BUILD_VERSION}" CADMARKUP_CHANNEL="${CADMARKUP_CHANNEL}")
# The app runs cadengine.exe to test STEP files in a separate process before importing them.
add_dependencies(cadmarkup cadengine_cli)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(cadmarkup PRIVATE -Wall -Wno-deprecated-declarations)
endif()

# Tests (ctest --test-dir app/build): unit tests for the markup text, and a check that runs
# the app on the examples with --shot --demo and looks at what came out.
option(CADMARKUP_TESTS "Build the app tests" ON)
if(CADMARKUP_TESTS)
  enable_testing()
  add_executable(fake_bambu tests/fake_bambu.cpp)
  target_link_libraries(fake_bambu PRIVATE Qt6::Core)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  find_package(doctest REQUIRED)
  add_executable(test_markup tests/test_markup.cpp tests/test_sheet.cpp tests/test_featurelinks.cpp tests/test_kicad.cpp
    src/markup.cpp src/sheet.cpp src/featurelinks.cpp src/kicad.cpp)
  target_include_directories(test_markup PRIVATE src)
  target_compile_definitions(test_markup PRIVATE CADMARKUP_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../test")
  target_link_libraries(test_markup PRIVATE Qt6::Core Qt6::Test doctest::doctest)
  add_test(NAME markup COMMAND test_markup)
  add_executable(test_chat tests/test_chat.cpp src/claudeprocess.cpp src/providerchats.cpp)
  target_link_libraries(test_chat PRIVATE Qt6::Gui Qt6::Concurrent doctest::doctest)
  add_test(NAME chat COMMAND test_chat)
  add_executable(test_datum_menu tests/test_datum_menu.cpp src/panels.cpp src/appmodel.cpp src/sheet.cpp src/theme.cpp)
  target_include_directories(test_datum_menu PRIVATE src)
  target_link_libraries(test_datum_menu PRIVATE cadengine Qt6::Widgets Qt6::Test Qt6::Svg)
  add_test(NAME datum_menu COMMAND test_datum_menu -platform offscreen)
  set_tests_properties(datum_menu PROPERTIES TIMEOUT 20)
  set_tests_properties(markup PROPERTIES TIMEOUT 60)

  add_executable(test_shot tests/test_shot.cpp)
  target_link_libraries(test_shot PRIVATE Qt6::Gui)
  add_test(NAME shot_examples COMMAND test_shot $<TARGET_FILE:cadmarkup> ${CMAKE_CURRENT_SOURCE_DIR}/../engine/examples)
  set_tests_properties(shot_examples PROPERTIES TIMEOUT 1200)
  add_test(NAME edit_dimensions COMMAND test_shot $<TARGET_FILE:cadmarkup> ${CMAKE_CURRENT_SOURCE_DIR}/../engine/examples --dimensions)
  set_tests_properties(edit_dimensions PROPERTIES TIMEOUT 300)
  add_test(NAME provider_chats COMMAND test_shot $<TARGET_FILE:cadmarkup> ${CMAKE_CURRENT_SOURCE_DIR}/../engine/examples --chats)
  set_tests_properties(provider_chats PROPERTIES TIMEOUT 300)

  add_executable(test_edit_perf tests/test_edit_perf.cpp)
  target_link_libraries(test_edit_perf PRIVATE Qt6::Gui)
  add_test(NAME edit_large_model COMMAND test_edit_perf $<TARGET_FILE:cadmarkup>
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit_feature_large.cad.json
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/part_visibility_large.cad.json)
  set_tests_properties(edit_large_model PROPERTIES TIMEOUT 960)
endif()
