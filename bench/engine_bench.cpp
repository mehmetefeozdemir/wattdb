#include <array>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "cases.h"
#include "harness.h"
#include "wattdb/engine.h"
#include "wattdb/wal_format.h"

namespace wattdb::bench {
namespace {

namespace fs = std::filesystem;

constexpr int kRuns = 7;
constexpr int kSyncRuns = 5;  // fsync cases are slow; fewer runs keep the total time bounded

constexpr int kSyncSingleWrites = 1'000;
constexpr int kNoSyncSingleWrites = 1'000'000;
constexpr int kSyncBatches = 200;              // fsync mode: every run does exactly 200 fsyncs
constexpr int kNoSyncBatchPoints = 1'000'000;  // no-fsync mode: 1M points per run
constexpr std::array<int, 4> kBatchSizes = {10, 100, 1'000, 10'000};
constexpr int kRecoveryPoints = 1'000'000;
constexpr int kRecoveryBatchSize = 1'000;
constexpr int kSizePoints = 100'000;

// Record sizes from the format description in wal_format.h, written out by
// hand so the measured file sizes are checked against the documented format.
constexpr std::uint64_t kRecordFrameBytes = 4 + 4;  // checksum + payload length
constexpr std::uint64_t kSingleRecordBytes = kRecordFrameBytes + 1 + 2 + kSeries.size() + 8 + 8;
constexpr std::uint64_t batch_record_bytes(std::uint64_t points) {
  return kRecordFrameBytes + 1 + 4 + 2 + kSeries.size() + 4 + (16 * points);
}

std::string_view mode_name(wal::SyncMode mode) {
  return mode == wal::SyncMode::kEveryWrite ? "fsync" : "no fsync";
}

std::vector<SeriesPoint> make_points(int count) {
  std::vector<SeriesPoint> points;
  points.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    points.push_back({.series = kSeries, .point = point_at(i)});
  }
  return points;
}

// Writes `points` into `dir`, one record per point (batch_size 1) or in
// batches, without fsync.
void fill(const fs::path& dir, std::span<const SeriesPoint> points, std::size_t batch_size) {
  Engine engine(dir, {.sync_mode = wal::SyncMode::kNone});
  if (batch_size == 1) {
    for (const SeriesPoint& entry : points) {
      engine.write(entry.series, entry.point);
    }
    return;
  }
  for (std::size_t first = 0; first < points.size(); first += batch_size) {
    engine.write_batch(points.subspan(first, std::min(batch_size, points.size() - first)));
  }
}

// Reopens `dir` and checks that exactly `expected` points come back.
void require_replayed(const fs::path& dir, std::size_t expected) {
  const Engine engine(dir);
  require(engine.recovery_report().points_replayed == expected, "reopen replays every point");
  require(engine.memtable().point_count() == expected, "reopened memtable holds every point");
}

// ---------------------------------------------------------------------------
// (c) write(), one point at a time
// ---------------------------------------------------------------------------

void run_single_write_cases(const Config& config) {
  print_section("Engine::write(), one point per call");
  for (const auto mode : {wal::SyncMode::kEveryWrite, wal::SyncMode::kNone}) {
    const bool sync = mode == wal::SyncMode::kEveryWrite;
    const int writes = sync ? kSyncSingleWrites : kNoSyncSingleWrites;
    const std::vector<SeriesPoint> input = make_points(writes);

    const Stats stats = measure(sync ? kSyncRuns : kRuns, [&] {
      const RunDir dir(config.base_dir);
      double seconds = 0;
      {
        Engine engine(dir.path(), {.sync_mode = mode});
        const Stopwatch watch;
        for (const SeriesPoint& entry : input) {
          engine.write(entry.series, entry.point);
        }
        seconds = watch.seconds();
        require(engine.memtable().point_count() == input.size(), "memtable holds every write");
      }
      require_replayed(dir.path(), input.size());
      return seconds;
    });
    print_row(mode_name(mode), static_cast<std::uint64_t>(writes), "writes/s", stats);
  }
}

// ---------------------------------------------------------------------------
// (d) write_batch()
// ---------------------------------------------------------------------------

void run_batch_cases(const Config& config) {
  print_section("Engine::write_batch(), one series");
  for (const auto mode : {wal::SyncMode::kEveryWrite, wal::SyncMode::kNone}) {
    const bool sync = mode == wal::SyncMode::kEveryWrite;
    for (const int batch_size : kBatchSizes) {
      const int points_per_run = sync ? kSyncBatches * batch_size : kNoSyncBatchPoints;
      const std::vector<SeriesPoint> input = make_points(points_per_run);
      const auto size = static_cast<std::size_t>(batch_size);

      const Stats stats = measure(sync ? kSyncRuns : kRuns, [&] {
        const RunDir dir(config.base_dir);
        double seconds = 0;
        {
          Engine engine(dir.path(), {.sync_mode = mode});
          const std::span<const SeriesPoint> all(input);
          const Stopwatch watch;
          for (std::size_t first = 0; first < all.size(); first += size) {
            engine.write_batch(all.subspan(first, size));
          }
          seconds = watch.seconds();
          require(engine.memtable().point_count() == input.size(), "memtable holds every point");
        }
        require_replayed(dir.path(), input.size());
        return seconds;
      });
      const std::string label =
          std::string(mode_name(mode)) + ", batches of " + std::to_string(batch_size);
      print_row(label, static_cast<std::uint64_t>(points_per_run), "points/s", stats);
      std::cout << "   = " << format_duration(stats.median * batch_size / points_per_run)
                << " per batch\n";
    }
  }
}

// ---------------------------------------------------------------------------
// (e) recovery
// ---------------------------------------------------------------------------

void run_recovery_cases(const Config& config) {
  print_section("reopen (recovery) of a log with 1,000,000 points, warm page cache");
  const std::vector<SeriesPoint> input = make_points(kRecoveryPoints);
  for (const std::size_t batch_size : {std::size_t{1}, std::size_t{kRecoveryBatchSize}}) {
    const RunDir dir(config.base_dir);
    fill(dir.path(), input, batch_size);  // not timed
    const auto log_bytes = fs::file_size(dir.path() / Engine::kWalFileName);

    const Stats stats = measure(kRuns, [&] {
      std::optional<Engine> engine;
      const Stopwatch watch;
      engine.emplace(dir.path());
      const double seconds = watch.seconds();
      require(engine->recovery_report().points_replayed == input.size(),
              "recovery replays every point");
      require(engine->recovery_report().discarded_bytes == 0, "the log is healthy");
      return seconds;  // the engine is destroyed after the timer stopped
    });
    const std::string label = batch_size == 1 ? "single records" : "batches of 1,000";
    print_row(label + " (" + std::to_string(log_bytes / 1'000'000) + " MB)",
              static_cast<std::uint64_t>(kRecoveryPoints), "points/s", stats);
  }
}

// ---------------------------------------------------------------------------
// (f) log size per point
// ---------------------------------------------------------------------------

void run_size_cases(const Config& config) {
  std::cout << "\n== log size per point (" << kSizePoints << " points, series name of "
            << kSeries.size() << " bytes; measured file size, checked against the format)\n"
            << std::left << std::setw(46) << "format" << std::right << std::setw(14)
            << "bytes/point" << std::setw(14) << "vs single\n";
  const std::vector<SeriesPoint> input = make_points(kSizePoints);
  const auto single_per_point = static_cast<double>(kSingleRecordBytes);
  std::vector<int> sizes = {1};
  sizes.insert(sizes.end(), kBatchSizes.begin(), kBatchSizes.end());
  for (const int batch_size : sizes) {
    const RunDir dir(config.base_dir);
    fill(dir.path(), input, static_cast<std::size_t>(batch_size));
    const std::uint64_t record_bytes =
        fs::file_size(dir.path() / Engine::kWalFileName) - wal::kFileHeaderSize;
    const auto points = static_cast<std::uint64_t>(kSizePoints);
    const auto batch = static_cast<std::uint64_t>(batch_size);
    const std::uint64_t expected = batch_size == 1 ? points * kSingleRecordBytes
                                                   : (points / batch) * batch_record_bytes(batch);
    require(record_bytes == expected, "log size matches the documented format");

    const double per_point = static_cast<double>(record_bytes) / static_cast<double>(points);
    const std::string label =
        batch_size == 1 ? "single records" : "batches of " + std::to_string(batch_size);
    std::cout << std::left << std::setw(46) << label << std::right << std::fixed
              << std::setprecision(2) << std::setw(14) << per_point << std::setw(12)
              << std::setprecision(0) << (100.0 * per_point / single_per_point) << " %\n";
  }
}

}  // namespace

void run_engine_benchmarks(const Config& config) {
  run_single_write_cases(config);
  run_batch_cases(config);
  run_recovery_cases(config);
  run_size_cases(config);
}

}  // namespace wattdb::bench
