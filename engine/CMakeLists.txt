cmake_minimum_required(VERSION 3.16)
project(cadengine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# OpenCascade (geometry kernel), kept behind src/kernel.h so it can be swapped later.
find_package(OpenCASCADE REQUIRED)
find_package(nlohmann_json REQUIRED)

add_library(cadengine STATIC src/placeholder.cpp)
target_include_directories(cadengine PUBLIC src ${OpenCASCADE_INCLUDE_DIR})
target_link_libraries(cadengine PUBLIC ${OpenCASCADE_LIBRARIES} nlohmann_json::nlohmann_json)
