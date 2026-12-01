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
  src/viewer.cpp
  src/viewer_markup.cpp
  src/markup.cpp
  src/theme.cpp
  src/panels.cpp
  src/mainwindow.cpp
  src/relay.cpp
  src/chatpanel.cpp
  src/claudeprocess.cpp
  app.qrc
  app.rc)
target_include_directories(cadmarkup SYSTEM PRIVATE ${OpenCASCADE_INCLUDE_DIR})
# The 3D view is OpenCascade's own viewer (AIS/V3d), so the app links the visualization toolkits.
target_link_libraries(cadmarkup PRIVATE cadengine Qt6::Widgets Qt6::Concurrent Qt6::Network Qt6::HttpServer Qt6::Svg
  TKernel TKMath TKG3d TKBRep TKTopAlgo TKService TKV3d TKOpenGl TKDESTL)
target_compile_definitions(cadmarkup PRIVATE _USE_MATH_DEFINES CADMARKUP_VERSION="${PROJECT_VERSION}")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(cadmarkup PRIVATE -Wall -Wno-deprecated-declarations)
endif()
