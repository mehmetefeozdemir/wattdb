# The benchmark program. Built in every preset (so CI keeps it compiling),
# but only meaningful in the release preset; it refuses to run otherwise.
add_executable(wattdb_bench
  engine_bench.cpp
  main.cpp
  memtable_bench.cpp)
target_link_libraries(wattdb_bench PRIVATE wattdb::wattdb)
wattdb_set_target_options(wattdb_bench)
