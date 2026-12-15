cmake_minimum_required(VERSION 3.24)

project(wattdb
  VERSION 0.1.0
  DESCRIPTION "A small time-series storage engine for sensor data"
  LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(WATTDB_BUILD_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
option(WATTDB_BUILD_BENCH "Build the benchmark program" ${PROJECT_IS_TOP_LEVEL})
option(WATTDB_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(WATTDB_CLANG_TIDY "Run clang-tidy on wattdb's own sources while compiling" OFF)
option(WATTDB_WERROR "Treat compiler warnings as errors" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# WHY: clang-tidy and editors read compile_commands.json to know the exact
# compiler flags for every file.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# WHY: the sanitizer flags are added to every target, GoogleTest included.
# Mixing instrumented and uninstrumented code can give false reports.
if(WATTDB_SANITIZE)
  if(MSVC)
    message(FATAL_ERROR "WATTDB_SANITIZE is only supported with GCC and Clang")
  endif()
  set(WATTDB_SANITIZER_FLAGS
    -fsanitize=address,undefined
    -fno-sanitize-recover=undefined  # WHY: make UB fail the test instead of only printing
    -fno-omit-frame-pointer)         # WHY: readable stack traces in sanitizer reports
  add_compile_options(${WATTDB_SANITIZER_FLAGS})
  add_link_options(${WATTDB_SANITIZER_FLAGS})
endif()

if(WATTDB_CLANG_TIDY)
  find_program(WATTDB_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
endif()

# Warnings and clang-tidy for wattdb's own targets only (not third-party code).
function(wattdb_set_target_options target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${WATTDB_WERROR}>:/WX>)
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
      $<$<BOOL:${WATTDB_WERROR}>:-Werror>)
  endif()
  if(WATTDB_CLANG_TIDY)
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${WATTDB_CLANG_TIDY_EXE}")
  endif()
endfunction()

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------
add_library(wattdb STATIC
  src/crc32c.cpp
  src/directory_lock.cpp
  src/engine.cpp
  src/memtable.cpp
  src/posix_file.cpp
  src/validation.cpp
  src/wal.cpp
  src/wal_format.cpp)
add_library(wattdb::wattdb ALIAS wattdb)
target_include_directories(wattdb PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_compile_features(wattdb PUBLIC cxx_std_20)
wattdb_set_target_options(wattdb)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(WATTDB_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Benchmarks (built, never run, in CI)
# ---------------------------------------------------------------------------
if(WATTDB_BUILD_BENCH)
  add_subdirectory(bench)
endif()
