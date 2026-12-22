cmake_minimum_required(VERSION 3.16)
project(cadengine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(CADENGINE_TESTS "Build the doctest test suite" ON)

# OpenCascade (geometry kernel), kept behind src/kernel.h so it can be swapped later.
find_package(OpenCASCADE REQUIRED)
find_package(nlohmann_json 3 REQUIRED)
find_package(Eigen3 CONFIG REQUIRED)

# Only the OCCT toolkits we use. STEP/STL moved into TKDESTEP/TKDESTL in OCCT 7.8.
set(OCCT_LIBS TKernel TKMath TKG2d TKG3d TKGeomBase TKBRep TKGeomAlgo TKTopAlgo TKPrim
              TKBO TKBool TKFillet TKOffset TKShHealing TKMesh TKXSBase
              TKCDF TKLCAF TKCAF TKXCAF TKHLR)
if(TARGET TKDESTEP)
  list(APPEND OCCT_LIBS TKDESTEP TKDESTL)
else()
  list(APPEND OCCT_LIBS TKSTEP TKSTEPBase TKSTEPAttr TKSTEP209 TKSTL TKXDESTEP)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  set(CADENGINE_WARNINGS -Wall -Wextra)
elseif(MSVC)
  set(CADENGINE_WARNINGS /W3 /permissive- /bigobj)
endif()

add_library(cadengine STATIC
  src/expr.cpp
  src/model.cpp
  src/kernel.cpp
  src/selectors.cpp
  src/sketchrelations.cpp
  src/sketchanalysis.cpp
  src/features.cpp
  src/engine.cpp
  src/mates.cpp
  src/platefea.cpp
  src/transient.cpp
  src/plateassembly.cpp
  src/platesection.cpp
  src/docops.cpp
  src/lint.cpp
  src/flex.cpp
  src/poses.cpp
  src/occt_kernel.cpp)
target_include_directories(cadengine PUBLIC src)
# OCCT is PRIVATE: code that uses the engine never sees OpenCascade headers.
target_include_directories(cadengine SYSTEM PRIVATE ${OpenCASCADE_INCLUDE_DIR})
target_link_libraries(cadengine PUBLIC nlohmann_json::nlohmann_json PRIVATE ${OCCT_LIBS} Eigen3::Eigen)
target_compile_options(cadengine PRIVATE ${CADENGINE_WARNINGS})
target_compile_definitions(cadengine PRIVATE _USE_MATH_DEFINES)

add_executable(cadengine_cli src/main.cpp)
set_target_properties(cadengine_cli PROPERTIES OUTPUT_NAME cadengine)
target_link_libraries(cadengine_cli PRIVATE cadengine)
target_compile_options(cadengine_cli PRIVATE ${CADENGINE_WARNINGS})

if(CADENGINE_TESTS)
  find_package(doctest REQUIRED)
  enable_testing()
  add_executable(cadengine_tests tests/test_main.cpp tests/test_model.cpp tests/test_engine.cpp tests/test_docops.cpp tests/test_patterns.cpp tests/test_parts.cpp tests/test_relations.cpp tests/test_analysis.cpp tests/test_lint.cpp tests/test_flex.cpp tests/test_poses.cpp tests/test_checks.cpp tests/test_speed.cpp)
  target_link_libraries(cadengine_tests PRIVATE cadengine doctest::doctest)
  target_sources(cadengine_tests PRIVATE tests/test_platefea.cpp)
  target_compile_options(cadengine_tests PRIVATE ${CADENGINE_WARNINGS})
  target_compile_definitions(cadengine_tests PRIVATE
    CADENGINE_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
    CADENGINE_APP_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../app/tests"
    CADENGINE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  include(doctest)
  doctest_discover_tests(cadengine_tests)
endif()
