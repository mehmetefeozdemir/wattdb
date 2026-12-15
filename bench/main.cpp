#include <sys/utsname.h>

#include <chrono>
#include <ctime>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include "cases.h"
#include "harness.h"

namespace {

namespace fs = std::filesystem;

// WHY: timings from an unoptimized build say nothing about the code, so the
// program refuses to run unless it was built with optimization (Release
// defines NDEBUG).
#ifdef NDEBUG
constexpr bool kOptimizedBuild = true;
#else
constexpr bool kOptimizedBuild = false;
#endif

void print_usage() { std::cerr << "usage: wattdb_bench [--dir <directory for temporary data>]\n"; }

void print_header(const fs::path& base_dir) {
  utsname system{};
  ::uname(&system);
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::cout << "wattdb benchmark\n"
            << "  date:      " << std::put_time(std::gmtime(&now), "%Y-%m-%d %H:%M UTC") << "\n"
            << "  system:    " << &system.sysname[0] << " " << &system.release[0] << " "
            << &system.machine[0] << "\n"
            << "  compiler:  " << __VERSION__ << "\n"
            << "  build:     optimized (NDEBUG)\n"
            << "  data dir:  " << base_dir.string() << "\n"
            << "  method:    1 warm-up run (not counted), then the runs shown; median, min and\n"
            << "             max of the time per run; per op and per second use the median\n"
            << "  notes:     'fsync' = synced on every write or batch ("
#ifdef __APPLE__
            << "macOS: F_FULLFSYNC, also empties the drive's own cache"
#else
            << "Linux: fdatasync"
#endif
            << ");\n"
            << "             'no fsync' survives a program crash but not a power loss;\n"
            << "             reopen times use a warm page cache (the log was just written)\n";
}

// Runs every benchmark; returns the program's exit code.
int run(const std::vector<std::string_view>& args) {
  if (!kOptimizedBuild) {
    std::cerr << "wattdb_bench: this build is not optimized (NDEBUG is not defined), so its\n"
                 "timings would be meaningless. Build and run the release preset:\n"
                 "  cmake --build --preset release && ./build/release/bench/wattdb_bench\n";
    return 2;
  }
  fs::path base_dir = fs::temp_directory_path();
  if (args.size() == 2 && args.at(0) == "--dir") {
    base_dir = args.at(1);
  } else if (!args.empty()) {
    print_usage();
    return 2;
  }

  fs::create_directories(base_dir);
  const wattdb::bench::Config config{.base_dir = base_dir};
  const wattdb::bench::Stopwatch total;
  print_header(base_dir);
  wattdb::bench::run_memtable_benchmarks(config);
  wattdb::bench::run_engine_benchmarks(config);
  std::cout << "\nall checks passed; total time " << wattdb::bench::format_duration(total.seconds())
            << "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    // Arguments after the program name.
    const std::vector<std::string_view> args(raw.begin() + 1, raw.end());
    return run(args);
  } catch (const std::exception& error) {
    std::cerr << "\nwattdb_bench: " << error.what() << "\n";
  } catch (...) {
    std::cerr << "\nwattdb_bench: unknown error\n";
  }
  return 1;
}
