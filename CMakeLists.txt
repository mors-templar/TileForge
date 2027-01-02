cmake_minimum_required(VERSION 3.22)
project(TileForge VERSION 0.1.0 LANGUAGES CXX)

if(NOT UNIX)
  message(FATAL_ERROR "TileForge uses fork, pipes and signals. Build it on Ubuntu (WSL and Docker work).")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TILEFORGE_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_library(tileforge_options INTERFACE)
target_compile_options(tileforge_options INTERFACE -Wall -Wextra -Wpedantic -Werror)
# GCC fuses multiply-adds on CPUs such as ARM64, which changes the last bits of a
# result. Turn that off so a seed gives the same map on every machine.
target_compile_options(tileforge_options INTERFACE -ffp-contract=off)
if(TILEFORGE_SANITIZE)
  target_compile_options(tileforge_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(tileforge_options INTERFACE -fsanitize=address,undefined)
endif()

# Sources are globbed so that adding a file to your module never means editing
# this shared file.
file(GLOB_RECURSE TILEFORGE_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/*.cpp)
add_library(tileforge_core STATIC ${TILEFORGE_SOURCES})
target_include_directories(tileforge_core PUBLIC ${CMAKE_SOURCE_DIR}/include PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tileforge_core PUBLIC tileforge_options)

add_executable(tileforge apps/main.cpp)
target_link_libraries(tileforge PRIVATE tileforge_core)
target_include_directories(tileforge PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(tileforge PRIVATE TILEFORGE_VERSION="${PROJECT_VERSION}")

add_executable(tileforge_present apps/present.cpp)
target_link_libraries(tileforge_present PRIVATE tileforge_core)
target_include_directories(tileforge_present PRIVATE ${CMAKE_SOURCE_DIR}/src)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
