#pragma once

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// A small benchmark harness: time only the work, repeat it, report the
// median and the spread (min/max).
namespace wattdb::bench {

// Measures elapsed time from its creation.
// WHY: steady_clock never jumps, unlike the wall clock, which can be set
// forward or back (for example by time synchronization) during a run.
class Stopwatch {
 public:
  [[nodiscard]] double seconds() const {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
  }

 private:
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

struct Stats {
  double median = 0;  // seconds
  double min = 0;
  double max = 0;
  int runs = 0;
};

inline Stats summarize(std::vector<double> seconds) {
  std::ranges::sort(seconds);
  const std::size_t n = seconds.size();
  const double median =
      n % 2 == 1 ? seconds.at(n / 2) : (seconds.at((n / 2) - 1) + seconds.at(n / 2)) / 2;
  return {
      .median = median,
      .min = seconds.front(),
      .max = seconds.back(),
      .runs = static_cast<int>(n),
  };
}

// Runs `run` once as a warm-up (its time is thrown away), then `runs` times.
// `run` prepares its own input, times only the work with a Stopwatch, checks
// the result, and returns the timed seconds.
// WHY: the first run is slower (empty CPU caches, memory not yet mapped, the
// CPU still at a low clock speed), so it would distort the result.
template <typename Run>
Stats measure(int runs, Run run) {
  (void)run();
  std::vector<double> seconds;
  seconds.reserve(static_cast<std::size_t>(runs));
  for (int i = 0; i < runs; ++i) {
    seconds.push_back(run());
  }
  return summarize(seconds);
}

// Stops the benchmark if a check fails, so a number is never reported for
// work that was not really done.
inline void require(bool ok, std::string_view what) {
  if (!ok) {
    throw std::runtime_error("check failed: " + std::string(what));
  }
}

// A new, empty directory under `base`, removed with everything inside when
// destroyed.
class RunDir {
 public:
  explicit RunDir(const std::filesystem::path& base) : path_(base / unique_name()) {
    require(std::filesystem::create_directories(path_), "run directory is new");
  }
  RunDir(const RunDir&) = delete;
  RunDir& operator=(const RunDir&) = delete;
  RunDir(RunDir&&) = delete;
  RunDir& operator=(RunDir&&) = delete;
  ~RunDir() {
    std::error_code ignored;  // WHY: a destructor must not throw
    std::filesystem::remove_all(path_, ignored);
  }

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

 private:
  static std::string unique_name() {
    static int counter = 0;
    return "wattdb-bench-" + std::to_string(::getpid()) + "-" + std::to_string(++counter);
  }

  std::filesystem::path path_;
};

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

inline std::string format_duration(double seconds) {
  std::ostringstream out;
  out << std::fixed;
  if (seconds < 1e-6) {
    out << std::setprecision(1) << seconds * 1e9 << " ns";
  } else if (seconds < 1e-3) {
    out << std::setprecision(2) << seconds * 1e6 << " us";
  } else if (seconds < 1) {
    out << std::setprecision(2) << seconds * 1e3 << " ms";
  } else {
    out << std::setprecision(2) << seconds << " s";
  }
  return out.str();
}

inline std::string format_rate(double per_second) {
  std::ostringstream out;
  out << std::fixed;
  if (per_second >= 1e6) {
    out << std::setprecision(2) << per_second / 1e6 << " M";
  } else if (per_second >= 1e3) {
    out << std::setprecision(1) << per_second / 1e3 << " K";
  } else {
    out << std::setprecision(0) << per_second << " ";
  }
  return out.str();
}

inline void print_section(std::string_view title) {
  std::cout << "\n== " << title << "\n"
            << std::left << std::setw(46) << "case" << std::right << std::setw(10) << "ops/run"
            << std::setw(11) << "median" << std::setw(11) << "min" << std::setw(11) << "max"
            << std::setw(12) << "per op" << std::setw(17) << "per second" << "  runs\n";
}

// One result line: the time for a whole run (median, min, max), then the
// time per operation and the operations per second, both from the median.
inline void print_row(std::string_view label, std::uint64_t ops_per_run, std::string_view op_unit,
                      const Stats& stats) {
  const auto ops = static_cast<double>(ops_per_run);
  std::cout << std::left << std::setw(46) << label << std::right << std::setw(10) << ops_per_run
            << std::setw(11) << format_duration(stats.median) << std::setw(11)
            << format_duration(stats.min) << std::setw(11) << format_duration(stats.max)
            << std::setw(12) << format_duration(stats.median / ops) << std::setw(17)
            << (format_rate(ops / stats.median) + std::string(op_unit)) << "  " << stats.runs
            << "\n";
}

}  // namespace wattdb::bench
