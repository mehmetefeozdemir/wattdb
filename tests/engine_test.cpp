#include "wattdb/engine.h"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "temp_dir.h"
#include "wattdb/wal_format.h"

namespace wattdb {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kSeries = "pickering.u4.turbine.bearing_temp_c";

std::vector<std::byte> read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte> bytes;
  bytes.reserve(chars.size());
  for (const char c : chars) {
    bytes.push_back(static_cast<std::byte>(c));
  }
  return bytes;
}

void write_file(const fs::path& path, const std::vector<std::byte>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (const std::byte b : bytes) {
    out.put(static_cast<char>(b));
  }
}

// Side files ("wal.log.corrupt-...") in `dir`, sorted by name.
std::vector<fs::path> side_files(const fs::path& dir) {
  std::vector<fs::path> found;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.path().filename().string().starts_with("wal.log.corrupt-")) {
      found.push_back(entry.path());
    }
  }
  std::ranges::sort(found);
  return found;
}

Point point_at(Timestamp ts) { return {.timestamp = ts, .value = static_cast<double>(ts) / 10.0}; }

// The side file a recovery reported; fails the test if there is none.
fs::path side_copy_of(const wal::RecoveryReport& report) {
  if (!report.discarded_copy.has_value()) {
    throw std::runtime_error("expected recovery to report a side file");
  }
  return *report.discarded_copy;
}

// Size of one record for kSeries (62 bytes: see wal_format.h).
std::size_t record_size() { return wal::encode_point_record(kSeries, point_at(1)).size(); }

class EngineTest : public ::testing::Test {
 protected:
  [[nodiscard]] fs::path db_dir() const { return dir_.path() / "db"; }
  [[nodiscard]] fs::path wal_path() const { return db_dir() / Engine::kWalFileName; }

  // Opens an engine, writes points with timestamps 1..count, closes it.
  void write_points(int count) const {
    Engine engine(db_dir());
    for (int i = 1; i <= count; ++i) {
      engine.write(kSeries, point_at(i));
    }
  }

 private:
  testing::TempDir dir_;
};

// ---------------------------------------------------------------------------
// Missing, empty and foreign files
// ---------------------------------------------------------------------------

TEST_F(EngineTest, MissingDirectoryAndLogAreCreated) {
  const Engine engine(db_dir());

  EXPECT_TRUE(engine.recovery_report().created);
  EXPECT_EQ(engine.recovery_report().records_replayed, 0U);
  EXPECT_TRUE(engine.memtable().empty());
  EXPECT_EQ(read_file(wal_path()), wal::encode_file_header());
}

TEST_F(EngineTest, MissingLogInAnExistingDirectoryIsCreated) {
  fs::create_directories(db_dir());

  const Engine engine(db_dir());

  EXPECT_TRUE(engine.recovery_report().created);
  EXPECT_EQ(read_file(wal_path()), wal::encode_file_header());
}

TEST_F(EngineTest, EmptyLogFileGetsAHeaderAndNoSideFile) {
  fs::create_directories(db_dir());
  write_file(wal_path(), {});

  const Engine engine(db_dir());

  EXPECT_FALSE(engine.recovery_report().created);
  EXPECT_EQ(engine.recovery_report().records_replayed, 0U);
  EXPECT_EQ(engine.recovery_report().discarded_bytes, 0U);
  EXPECT_FALSE(engine.recovery_report().discarded_copy.has_value());
  EXPECT_EQ(read_file(wal_path()), wal::encode_file_header());
  EXPECT_TRUE(side_files(db_dir()).empty());
}

TEST_F(EngineTest, CutOffHeaderIsSavedAndTheLogStartsFresh) {
  fs::create_directories(db_dir());
  const std::vector<std::byte> torn = {std::byte{'W'}, std::byte{'W'}, std::byte{'A'}};
  write_file(wal_path(), torn);

  const Engine engine(db_dir());

  EXPECT_EQ(engine.recovery_report().stop_reason, wal::StopReason::kTruncatedHeader);
  ASSERT_TRUE(engine.recovery_report().discarded_copy.has_value());
  EXPECT_EQ(read_file(side_copy_of(engine.recovery_report())), torn);
  EXPECT_EQ(read_file(wal_path()), wal::encode_file_header());
}

TEST_F(EngineTest, ForeignFileIsRejectedAndLeftUnchanged) {
  fs::create_directories(db_dir());
  const std::vector<std::byte> foreign = {
      std::byte{'h'}, std::byte{'e'}, std::byte{'l'}, std::byte{'l'}, std::byte{'o'},
  };
  write_file(wal_path(), foreign);

  EXPECT_THROW(Engine{db_dir()}, wal::FormatError);
  EXPECT_EQ(read_file(wal_path()), foreign);
  EXPECT_TRUE(side_files(db_dir()).empty());
}

// ---------------------------------------------------------------------------
// Crash cases: cut-off and damaged records
// ---------------------------------------------------------------------------

TEST_F(EngineTest, CutInTheMiddleOfARecordKeepsTheEarlierRecords) {
  write_points(3);
  const std::vector<std::byte> full = read_file(wal_path());
  const std::size_t two_records = wal::kFileHeaderSize + (2 * record_size());
  const std::size_t cut_size = two_records + (record_size() / 2);  // middle of record 3
  fs::resize_file(wal_path(), cut_size);

  const Engine engine(db_dir());

  const auto& report = engine.recovery_report();
  EXPECT_EQ(report.records_replayed, 2U);
  EXPECT_EQ(report.stop_reason, wal::StopReason::kTruncatedRecord);
  EXPECT_EQ(report.discarded_bytes, cut_size - two_records);
  EXPECT_EQ(fs::file_size(wal_path()), two_records);
  EXPECT_EQ(engine.range(kSeries, 0, 100), (std::vector<Point>{point_at(1), point_at(2)}));

  // The cut-off bytes are in the side file, byte for byte.
  ASSERT_TRUE(report.discarded_copy.has_value());
  const std::vector<std::byte> expected_tail(
      full.begin() + static_cast<std::ptrdiff_t>(two_records),
      full.begin() + static_cast<std::ptrdiff_t>(cut_size));
  EXPECT_EQ(read_file(side_copy_of(report)), expected_tail);
}

TEST_F(EngineTest, NewWritesAfterACutOffTailSurviveTheNextOpen) {
  write_points(3);
  fs::resize_file(wal_path(), fs::file_size(wal_path()) - 5);
  {
    Engine engine(db_dir());
    engine.write(kSeries, point_at(10));
  }

  const Engine reopened(db_dir());

  EXPECT_EQ(reopened.recovery_report().stop_reason, wal::StopReason::kEndOfLog);
  EXPECT_FALSE(reopened.recovery_report().discarded_copy.has_value());
  EXPECT_EQ(reopened.range(kSeries, 0, 100),
            (std::vector<Point>{point_at(1), point_at(2), point_at(10)}));
  EXPECT_EQ(side_files(db_dir()).size(), 1U);  // only the one from the first reopen
}

TEST_F(EngineTest, FlippedByteInsideARecordDropsItAndEverythingAfter) {
  write_points(3);
  std::vector<std::byte> log = read_file(wal_path());
  const std::size_t second_start = wal::kFileHeaderSize + record_size();
  log.at(second_start + 30) ^= std::byte{0x01};  // a byte inside record 2's name
  write_file(wal_path(), log);

  const Engine engine(db_dir());

  const auto& report = engine.recovery_report();
  EXPECT_EQ(report.records_replayed, 1U);
  EXPECT_EQ(report.stop_reason, wal::StopReason::kChecksumMismatch);
  EXPECT_EQ(report.discarded_bytes, 2 * record_size());
  EXPECT_EQ(engine.range(kSeries, 0, 100), (std::vector<Point>{point_at(1)}));
  EXPECT_EQ(fs::file_size(wal_path()), second_start);

  // Records 2 and 3 (with the flipped byte) are kept in the side file.
  ASSERT_TRUE(report.discarded_copy.has_value());
  const std::vector<std::byte> expected_tail(
      log.begin() + static_cast<std::ptrdiff_t>(second_start), log.end());
  EXPECT_EQ(read_file(side_copy_of(report)), expected_tail);
}

// ---------------------------------------------------------------------------
// Side file (never destroy data silently)
// ---------------------------------------------------------------------------

TEST_F(EngineTest, SideFileIsNamedInTheReportAndLivesNextToTheLog) {
  write_points(2);
  fs::resize_file(wal_path(), fs::file_size(wal_path()) - 1);

  const Engine engine(db_dir());

  ASSERT_TRUE(engine.recovery_report().discarded_copy.has_value());
  const fs::path copy = side_copy_of(engine.recovery_report());
  EXPECT_EQ(copy.parent_path(), db_dir());
  EXPECT_TRUE(copy.filename().string().starts_with("wal.log.corrupt-"));
  EXPECT_EQ(side_files(db_dir()), std::vector<fs::path>{copy});
  EXPECT_EQ(fs::file_size(copy), record_size() - 1);
}

TEST_F(EngineTest, ASecondCorruptionNeverOverwritesTheFirstSideFile) {
  write_points(2);
  fs::resize_file(wal_path(), fs::file_size(wal_path()) - 1);
  fs::path first_copy;
  std::vector<std::byte> first_content;
  {
    const Engine engine(db_dir());
    first_copy = side_copy_of(engine.recovery_report());
    first_content = read_file(first_copy);
  }
  // Damage the log again right away; the second side file may get the same
  // millisecond timestamp, so its name must still be different.
  {
    Engine engine(db_dir());
    engine.write(kSeries, point_at(20));
  }
  fs::resize_file(wal_path(), fs::file_size(wal_path()) - 3);

  const Engine engine(db_dir());

  const auto files = side_files(db_dir());
  ASSERT_EQ(files.size(), 2U);
  EXPECT_NE(side_copy_of(engine.recovery_report()), first_copy);
  EXPECT_EQ(read_file(first_copy), first_content);
}

// ---------------------------------------------------------------------------
// Replaying the same log twice
// ---------------------------------------------------------------------------

TEST_F(EngineTest, ReopeningTwiceGivesTheSameDataAndLeavesTheLogUnchanged) {
  write_points(5);
  const std::vector<std::byte> log_before = read_file(wal_path());

  std::vector<Point> first;
  std::vector<Point> second;
  {
    const Engine engine(db_dir());
    first = engine.range(kSeries, 0, 100);
  }
  {
    const Engine engine(db_dir());
    second = engine.range(kSeries, 0, 100);
  }

  EXPECT_EQ(first.size(), 5U);
  EXPECT_EQ(first, second);
  EXPECT_EQ(read_file(wal_path()), log_before);
  EXPECT_TRUE(side_files(db_dir()).empty());
}

TEST_F(EngineTest, ReplayingTheSameLogTwiceIntoOneMemtableChangesNothing) {
  // WHY: duplicates are last-write-wins, so applying a record a second time
  // gives the same result ("idempotent"). A crash during replay can therefore
  // never double-count a point.
  {
    Engine engine(db_dir());
    engine.write(kSeries, point_at(1));
    engine.write(kSeries, {.timestamp = 1, .value = 99.0});  // overwrite
    engine.write(kSeries, point_at(2));
  }
  Memtable once;
  Memtable twice;
  const auto insert_into = [](Memtable& table) {
    return [&table](std::string_view series, Point point) { table.insert(series, point); };
  };
  (void)wal::recover(wal_path(), insert_into(once));
  (void)wal::recover(wal_path(), insert_into(twice));
  (void)wal::recover(wal_path(), insert_into(twice));

  EXPECT_EQ(twice.point_count(), once.point_count());
  EXPECT_EQ(twice.range(kSeries, 0, 100), once.range(kSeries, 0, 100));
  EXPECT_EQ(once.range(kSeries, 0, 100),
            (std::vector<Point>{{.timestamp = 1, .value = 99.0}, point_at(2)}));
}

// ---------------------------------------------------------------------------
// A real process crash
// ---------------------------------------------------------------------------

// Writes points in a child process that then kills itself with SIGKILL (no
// destructors, no clean shutdown), and returns how the child ended.
int write_then_kill_child(const fs::path& dir, wal::SyncMode mode, int count) {
  const pid_t pid = ::fork();
  if (pid == 0) {
    // Child process.
    Engine engine(dir, {.sync_mode = mode});
    for (int i = 1; i <= count; ++i) {
      engine.write(kSeries, point_at(i));
    }
    ::kill(::getpid(), SIGKILL);
    ::_exit(1);  // not reached
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  return status;
}

TEST_F(EngineTest, ConfirmedWritesSurviveAProcessCrash) {
  for (const auto mode : {wal::SyncMode::kEveryWrite, wal::SyncMode::kNone}) {
    const fs::path dir = db_dir() / (mode == wal::SyncMode::kEveryWrite ? "sync" : "nosync");

    const int status = write_then_kill_child(dir, mode, 50);
    ASSERT_TRUE(WIFSIGNALED(status));
    ASSERT_EQ(WTERMSIG(status), SIGKILL);

    const Engine engine(dir);
    EXPECT_EQ(engine.recovery_report().records_replayed, 50U);
    EXPECT_EQ(engine.recovery_report().stop_reason, wal::StopReason::kEndOfLog);
    EXPECT_EQ(engine.memtable().point_count(), 50U);
  }
}

// ---------------------------------------------------------------------------
// Normal behaviour through the engine
// ---------------------------------------------------------------------------

TEST_F(EngineTest, OutOfOrderAndDuplicateWritesSurviveAReopen) {
  {
    Engine engine(db_dir());
    engine.write(kSeries, point_at(30));
    engine.write(kSeries, point_at(10));
    engine.write(kSeries, {.timestamp = 30, .value = 7.0});
    engine.write("unit1.pressure_kpa", point_at(5));
  }

  const Engine engine(db_dir());

  EXPECT_EQ(engine.range(kSeries, 0, 100),
            (std::vector<Point>{point_at(10), {.timestamp = 30, .value = 7.0}}));
  EXPECT_EQ(engine.range("unit1.pressure_kpa", 0, 100), std::vector<Point>{point_at(5)});
  EXPECT_EQ(engine.memtable().series_count(), 2U);
}

TEST_F(EngineTest, InvalidWriteStoresNothingAnywhere) {
  Engine engine(db_dir());
  const auto log_size = fs::file_size(wal_path());

  EXPECT_THROW(engine.write("", point_at(1)), std::invalid_argument);
  EXPECT_THROW(engine.write(kSeries, {.timestamp = 1, .value = std::nan("")}),
               std::invalid_argument);

  EXPECT_TRUE(engine.memtable().empty());
  EXPECT_EQ(fs::file_size(wal_path()), log_size);
  engine.write(kSeries, point_at(1));  // still usable
  EXPECT_EQ(engine.memtable().point_count(), 1U);
}

TEST_F(EngineTest, NoSyncModeRoundTrips) {
  {
    Engine engine(db_dir(), {.sync_mode = wal::SyncMode::kNone});
    engine.write(kSeries, point_at(1));
    engine.write(kSeries, point_at(2));
  }
  const Engine engine(db_dir());
  EXPECT_EQ(engine.range(kSeries, 0, 100), (std::vector<Point>{point_at(1), point_at(2)}));
}

}  // namespace
}  // namespace wattdb
