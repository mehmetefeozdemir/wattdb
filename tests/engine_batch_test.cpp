#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <csignal>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "child_process.h"
#include "file_util.h"
#include "temp_dir.h"
#include "wattdb/engine.h"
#include "wattdb/wal_format.h"

namespace wattdb {
namespace {

namespace fs = std::filesystem;
using testing::read_file;
using testing::side_files;
using testing::write_file;

constexpr std::string_view kTemp = "pickering.u4.turbine.bearing_temp_c";
constexpr std::string_view kPressure = "unit1.pressure_kpa";

Point point_at(Timestamp ts) { return {.timestamp = ts, .value = static_cast<double>(ts) / 10.0}; }

// `count` points of kTemp with timestamps first, first + 1, ...
std::vector<SeriesPoint> temp_batch(Timestamp first, int count) {
  std::vector<SeriesPoint> batch;
  batch.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    batch.push_back({.series = kTemp, .point = point_at(first + i)});
  }
  return batch;
}

std::vector<Point> temp_points(Timestamp first, int count) {
  std::vector<Point> points;
  points.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    points.push_back(point_at(first + i));
  }
  return points;
}

std::size_t single_record_size() { return wal::encode_point_record(kTemp, point_at(1)).size(); }

std::vector<std::byte> version_1_header() {
  auto header = wal::encode_file_header();
  header.at(4) = std::byte{1};
  return header;
}

std::vector<std::byte> bytes_from(const std::vector<std::byte>& bytes, std::size_t begin,
                                  std::size_t end) {
  return {bytes.begin() + static_cast<std::ptrdiff_t>(begin),
          bytes.begin() + static_cast<std::ptrdiff_t>(end)};
}

// True if `call` throws an exception of type E (or one derived from it).
template <typename E, typename Call>
bool throws(Call call) {
  try {
    call();
  } catch (const E&) {
    return true;
  }
  return false;
}

// The message of the std::invalid_argument that write_batch throws, or "".
std::string write_batch_error(Engine& engine, const std::vector<SeriesPoint>& batch) {
  try {
    engine.write_batch(batch);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "";
}

class EngineBatchTest : public ::testing::Test {
 protected:
  [[nodiscard]] fs::path db_dir() const { return dir_.path() / "db"; }
  [[nodiscard]] fs::path wal_path() const { return db_dir() / Engine::kWalFileName; }

 private:
  testing::TempDir dir_;
};

// ---------------------------------------------------------------------------
// Normal behaviour
// ---------------------------------------------------------------------------

TEST_F(EngineBatchTest, BatchIsStoredAndReplayedAsOneRecord) {
  const std::vector<SeriesPoint> batch = {
      {.series = kTemp, .point = point_at(2)},
      {.series = kTemp, .point = point_at(1)},
      {.series = kPressure, .point = point_at(1)},
      {.series = kTemp, .point = {.timestamp = 2, .value = 99.0}},  // last write wins
  };
  const std::vector<Point> expected_temp = {point_at(1), {.timestamp = 2, .value = 99.0}};
  {
    Engine engine(db_dir());
    engine.write_batch(batch);
    EXPECT_EQ(engine.range(kTemp, 0, 100), expected_temp);
  }

  const Engine reopened(db_dir());

  EXPECT_EQ(reopened.recovery_report().records_replayed, 1U);
  EXPECT_EQ(reopened.recovery_report().points_replayed, 4U);
  EXPECT_EQ(reopened.range(kTemp, 0, 100), expected_temp);
  EXPECT_EQ(reopened.range(kPressure, 0, 100), std::vector<Point>{point_at(1)});
}

TEST_F(EngineBatchTest, BatchesAndSingleWritesKeepTheirOrder) {
  {
    Engine engine(db_dir());
    engine.write(kTemp, {.timestamp = 1, .value = 1.0});
    engine.write_batch(
        std::vector<SeriesPoint>{{.series = kTemp, .point = {.timestamp = 1, .value = 5.0}}});
    engine.write(kTemp, {.timestamp = 1, .value = 7.0});
  }

  const Engine reopened(db_dir());

  EXPECT_EQ(reopened.recovery_report().records_replayed, 3U);
  EXPECT_EQ(reopened.range(kTemp, 0, 100), (std::vector<Point>{{.timestamp = 1, .value = 7.0}}));
}

TEST_F(EngineBatchTest, EmptyBatchWritesNothing) {
  Engine engine(db_dir());
  const auto log_size = fs::file_size(wal_path());

  engine.write_batch({});

  EXPECT_EQ(fs::file_size(wal_path()), log_size);
  EXPECT_TRUE(engine.memtable().empty());
}

// ---------------------------------------------------------------------------
// All or nothing
// ---------------------------------------------------------------------------

TEST_F(EngineBatchTest, BatchWithOneInvalidPointStoresNothing) {
  {
    Engine engine(db_dir());
    const auto log_size = fs::file_size(wal_path());
    auto with_nan = temp_batch(1, 5);
    with_nan.at(3).point.value = std::nan("");
    auto with_empty_name = temp_batch(1, 5);
    with_empty_name.at(0).series = "";

    EXPECT_NE(write_batch_error(engine, with_nan).find("batch point 3:"), std::string::npos);
    EXPECT_NE(write_batch_error(engine, with_empty_name).find("batch point 0:"), std::string::npos);

    EXPECT_EQ(fs::file_size(wal_path()), log_size);  // nothing in the log
    EXPECT_TRUE(engine.memtable().empty());          // nothing in memory
    engine.write_batch(temp_batch(1, 2));            // still usable
  }

  const Engine reopened(db_dir());
  EXPECT_EQ(reopened.recovery_report().points_replayed, 2U);
}

TEST_F(EngineBatchTest, BatchCutInTheMiddleIsDiscardedWholeAndSaved) {
  {
    Engine engine(db_dir());
    engine.write(kTemp, point_at(1));
    engine.write_batch(temp_batch(10, 20));
  }
  const std::vector<std::byte> full = read_file(wal_path());
  const std::size_t batch_start = wal::kFileHeaderSize + single_record_size();
  const std::size_t cut_size = batch_start + ((full.size() - batch_start) / 2);
  fs::resize_file(wal_path(), cut_size);

  const Engine engine(db_dir());

  const auto& report = engine.recovery_report();
  EXPECT_EQ(report.records_replayed, 1U);
  EXPECT_EQ(report.points_replayed, 1U);  // none of the 20 batch points
  EXPECT_EQ(report.stop_reason, wal::StopReason::kTruncatedRecord);
  EXPECT_EQ(engine.range(kTemp, 0, 100), std::vector<Point>{point_at(1)});
  EXPECT_EQ(fs::file_size(wal_path()), batch_start);
  ASSERT_EQ(side_files(db_dir()).size(), 1U);
  EXPECT_EQ(read_file(side_files(db_dir()).front()), bytes_from(full, batch_start, cut_size));
}

TEST_F(EngineBatchTest, FlippedByteInsideABatchDiscardsTheWholeBatch) {
  {
    Engine engine(db_dir());
    engine.write(kTemp, point_at(1));
    engine.write_batch(temp_batch(10, 20));
  }
  std::vector<std::byte> log = read_file(wal_path());
  const std::size_t batch_start = wal::kFileHeaderSize + single_record_size();
  log.at(log.size() - 20) ^= std::byte{0x01};  // inside the last point of the batch
  write_file(wal_path(), log);

  const Engine engine(db_dir());

  EXPECT_EQ(engine.recovery_report().stop_reason, wal::StopReason::kChecksumMismatch);
  EXPECT_EQ(engine.recovery_report().points_replayed, 1U);
  EXPECT_EQ(fs::file_size(wal_path()), batch_start);
  ASSERT_EQ(side_files(db_dir()).size(), 1U);
  EXPECT_EQ(read_file(side_files(db_dir()).front()), bytes_from(log, batch_start, log.size()));
}

// ---------------------------------------------------------------------------
// Format versions
// ---------------------------------------------------------------------------

TEST_F(EngineBatchTest, VersionOneLogIsUpgradedOnOpen) {
  fs::create_directories(db_dir());
  std::vector<std::byte> old_log = version_1_header();
  for (const auto& record : {
           wal::encode_point_record(kTemp, point_at(1)),
           wal::encode_point_record(kPressure, point_at(2)),
       }) {
    old_log.insert(old_log.end(), record.begin(), record.end());
  }
  write_file(wal_path(), old_log);
  {
    Engine engine(db_dir());

    const auto& report = engine.recovery_report();
    EXPECT_TRUE(report.upgraded);
    EXPECT_EQ(report.points_replayed, 2U);
    EXPECT_EQ(report.stop_reason, wal::StopReason::kEndOfLog);
    EXPECT_TRUE(side_files(db_dir()).empty());
    // Only the header changed: version 1 -> 2; the records are untouched.
    const std::vector<std::byte> upgraded = read_file(wal_path());
    EXPECT_EQ(bytes_from(upgraded, 0, wal::kFileHeaderSize), wal::encode_file_header());
    EXPECT_EQ(bytes_from(upgraded, wal::kFileHeaderSize, upgraded.size()),
              bytes_from(old_log, wal::kFileHeaderSize, old_log.size()));

    engine.write_batch(temp_batch(10, 3));
  }

  const Engine reopened(db_dir());

  EXPECT_FALSE(reopened.recovery_report().upgraded);
  EXPECT_EQ(reopened.recovery_report().records_replayed, 3U);
  EXPECT_EQ(reopened.recovery_report().points_replayed, 5U);
  EXPECT_EQ(reopened.range(kTemp, 0, 100),
            (std::vector<Point>{point_at(1), point_at(10), point_at(11), point_at(12)}));
  EXPECT_EQ(reopened.range(kPressure, 0, 100), std::vector<Point>{point_at(2)});
}

TEST_F(EngineBatchTest, VersionOneLogWithACutOffTailIsSavedCutAndUpgraded) {
  fs::create_directories(db_dir());
  std::vector<std::byte> old_log = version_1_header();
  for (const auto& record : {
           wal::encode_point_record(kTemp, point_at(1)),
           wal::encode_point_record(kTemp, point_at(2)),
       }) {
    old_log.insert(old_log.end(), record.begin(), record.end());
  }
  old_log.resize(old_log.size() - 5);
  write_file(wal_path(), old_log);

  const Engine engine(db_dir());

  EXPECT_TRUE(engine.recovery_report().upgraded);
  EXPECT_EQ(engine.recovery_report().points_replayed, 1U);
  EXPECT_EQ(side_files(db_dir()).size(), 1U);
  EXPECT_EQ(fs::file_size(wal_path()), wal::kFileHeaderSize + single_record_size());
  EXPECT_EQ(bytes_from(read_file(wal_path()), 0, wal::kFileHeaderSize), wal::encode_file_header());
}

TEST_F(EngineBatchTest, VersionTwoLogWithOnlySingleRecordsReplays) {
  {
    Engine engine(db_dir());
    for (int i = 1; i <= 3; ++i) {
      engine.write(kTemp, point_at(i));
    }
  }
  const std::vector<std::byte> log_before = read_file(wal_path());
  ASSERT_EQ(bytes_from(log_before, 0, wal::kFileHeaderSize), wal::encode_file_header());
  ASSERT_EQ(log_before.at(4), std::byte{2});

  const Engine reopened(db_dir());

  const auto& report = reopened.recovery_report();
  EXPECT_FALSE(report.upgraded);
  EXPECT_EQ(report.records_replayed, 3U);
  EXPECT_EQ(report.points_replayed, 3U);
  EXPECT_EQ(report.stop_reason, wal::StopReason::kEndOfLog);
  EXPECT_EQ(reopened.range(kTemp, 0, 100), temp_points(1, 3));
  EXPECT_EQ(read_file(wal_path()), log_before);
}

// ---------------------------------------------------------------------------
// Real crashes and real I/O errors
// ---------------------------------------------------------------------------

TEST_F(EngineBatchTest, ConfirmedBatchesSurviveAProcessCrash) {
  constexpr int kBatches = 20;
  constexpr int kPointsPerBatch = 50;
  for (const auto mode : {wal::SyncMode::kEveryWrite, wal::SyncMode::kNone}) {
    const fs::path dir = db_dir() / (mode == wal::SyncMode::kEveryWrite ? "sync" : "nosync");

    const int status = testing::run_in_child([&] {
      Engine engine(dir, {.sync_mode = mode});
      for (int b = 0; b < kBatches; ++b) {
        engine.write_batch(
            temp_batch(static_cast<Timestamp>(b) * kPointsPerBatch, kPointsPerBatch));
      }
      ::kill(::getpid(), SIGKILL);  // no destructors, no clean shutdown
      return 1;                     // not reached
    });
    ASSERT_TRUE(WIFSIGNALED(status));
    ASSERT_EQ(WTERMSIG(status), SIGKILL);

    const Engine engine(dir);
    EXPECT_EQ(engine.recovery_report().records_replayed, static_cast<std::uint64_t>(kBatches));
    EXPECT_EQ(engine.recovery_report().points_replayed,
              static_cast<std::uint64_t>(kBatches * kPointsPerBatch));
    EXPECT_EQ(engine.memtable().point_count(),
              static_cast<std::size_t>(kBatches * kPointsPerBatch));
  }
}

TEST_F(EngineBatchTest, IOErrorInsideABatchStopsTheWriterAndRecoveryCleansUp) {
  // WHY: a real I/O error, made with a file size limit (RLIMIT_FSIZE): the
  // operating system refuses to let this process grow any file beyond the
  // limit, so the batch is only partly written and write() then fails with
  // EFBIG. It runs in a child process so the limit does not affect other tests.
  constexpr rlim_t kRoomForPartOfTheBatch = 100;
  const int status = testing::run_in_child([&] {
    Engine engine(db_dir());
    engine.write(kTemp, point_at(1));
    // WHY: by default, hitting the limit sends the SIGXFSZ signal, which ends
    // the process; ignored, write() returns the error instead.
    if (std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR) {
      return 10;
    }
    const rlim_t limit = fs::file_size(wal_path()) + kRoomForPartOfTheBatch;
    const rlimit file_size_limit{.rlim_cur = limit, .rlim_max = limit};
    if (::setrlimit(RLIMIT_FSIZE, &file_size_limit) != 0) {
      return 11;
    }
    // 1,654 bytes, more than the limit allows.
    if (!throws<std::system_error>([&] { engine.write_batch(temp_batch(10, 100)); })) {
      return 12;
    }
    // The writer has stopped: every later write fails, even an empty batch.
    if (!throws<std::runtime_error>([&] { engine.write_batch({}); })) {
      return 13;
    }
    if (!throws<std::runtime_error>([&] { engine.write(kTemp, point_at(2)); })) {
      return 14;
    }
    return engine.memtable().point_count() == 1 ? 0 : 15;
  });
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0) << "child exit code (see the returns above)";

  const Engine engine(db_dir());

  const auto& report = engine.recovery_report();
  EXPECT_EQ(report.points_replayed, 1U);
  EXPECT_EQ(engine.range(kTemp, 0, 100), std::vector<Point>{point_at(1)});
  EXPECT_EQ(fs::file_size(wal_path()), wal::kFileHeaderSize + single_record_size());
  // The partly written batch (up to the limit) was saved, then cut off.
  EXPECT_EQ(report.discarded_bytes, kRoomForPartOfTheBatch);
  EXPECT_EQ(side_files(db_dir()).size(), 1U);
}

}  // namespace
}  // namespace wattdb
