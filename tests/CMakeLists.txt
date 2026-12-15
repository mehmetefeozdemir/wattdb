include(FetchContent)

# WHY: download a pinned GoogleTest release instead of using a system copy,
# so macOS and Linux build against exactly the same version.
# The hash makes the build fail if the downloaded archive is ever different.
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
  URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(wattdb_tests
  crc32c_test.cpp
  directory_lock_test.cpp
  engine_batch_test.cpp
  engine_test.cpp
  memtable_test.cpp
  point_test.cpp
  wal_format_test.cpp
  wal_test.cpp)
target_link_libraries(wattdb_tests PRIVATE wattdb::wattdb GTest::gtest_main)
wattdb_set_target_options(wattdb_tests)

# WHY: registers every TEST() as its own CTest test, so ctest reports
# each one separately instead of one pass/fail for the whole executable.
gtest_discover_tests(wattdb_tests DISCOVERY_MODE PRE_TEST)
