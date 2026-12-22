cmake_minimum_required(VERSION 3.25)

project(assetd
  VERSION 0.1.0
  DESCRIPTION "Asset monitoring and preventive-maintenance engine"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ASSETD_BUILD_TESTS "Build the GoogleTest suite" ON)
option(ASSETD_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(ASSETD_SANITIZERS "" CACHE STRING
  "Comma-separated sanitizers for GCC/Clang, e.g. 'address,undefined' or 'thread'")

find_package(Threads REQUIRED)

# Sanitizers are applied to every target (including GoogleTest) so that the whole
# test binary is instrumented. ThreadSanitizer in particular needs that.
if(ASSETD_SANITIZERS)
  if(MSVC)
    message(FATAL_ERROR "ASSETD_SANITIZERS is only wired up for GCC and Clang")
  endif()
  add_compile_options(-fsanitize=${ASSETD_SANITIZERS} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=${ASSETD_SANITIZERS})
endif()

# Warning flags live on an interface target so they apply to our code only,
# not to third-party code pulled in with FetchContent.
add_library(assetd_warnings INTERFACE)
if(MSVC)
  target_compile_options(assetd_warnings INTERFACE /W4 /permissive- /utf-8)
  if(ASSETD_WARNINGS_AS_ERRORS)
    target_compile_options(assetd_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(assetd_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast
    -Woverloaded-virtual -Wimplicit-fallthrough)
  if(ASSETD_WARNINGS_AS_ERRORS)
    target_compile_options(assetd_warnings INTERFACE -Werror)
  endif()
endif()

add_library(assetd_core
  src/asset.cpp
  src/asset_registry.cpp
  src/assets.cpp
  src/csv.cpp
  src/engine.cpp
  src/file_handle.cpp
  src/reading_source.cpp
  src/scheduler.cpp
  src/time.cpp
  src/work_order.cpp)
target_include_directories(assetd_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(assetd_core
  PUBLIC Threads::Threads
  PRIVATE assetd_warnings)

add_executable(assetd app/main.cpp)
target_link_libraries(assetd PRIVATE assetd_core assetd_warnings)

if(ASSETD_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  add_subdirectory(tests)
endif()
