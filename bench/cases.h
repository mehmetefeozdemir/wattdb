#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

#include "wattdb/point.h"

namespace wattdb::bench {

struct Config {
  std::filesystem::path base_dir;  // where run directories are created
};

// The same 35-byte name as in the tests. Record sizes depend on it.
inline constexpr std::string_view kSeries = "pickering.u4.turbine.bearing_temp_c";

// In-order points are 10 ms apart (a 100 Hz sensor), starting at
// 2023-11-14 22:13:20 UTC. WHY 10 ms: late points need free timestamps
// between two in-order points.
inline constexpr Timestamp kStart = 1'700'000'000'000;
inline constexpr Timestamp kStep = 10;

// The index-th in-order point.
inline Point point_at(std::int64_t index) {
  return {.timestamp = kStart + (index * kStep), .value = static_cast<double>(index) * 0.25};
}

void run_memtable_benchmarks(const Config& config);
void run_engine_benchmarks(const Config& config);

}  // namespace wattdb::bench
