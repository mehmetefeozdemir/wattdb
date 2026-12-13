#include "wattdb/wal.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "temp_dir.h"

namespace wattdb::wal {
namespace {

struct Write {
  std::string series;
  Point point;
  friend bool operator==(const Write&, const Write&) = default;
};

struct Recovered {
  RecoveryReport report;
  std::vector<Write> writes;
};

Recovered recover_all(const std::filesystem::path& path) {
  Recovered recovered;
  recovered.report = recover(path, [&recovered](std::string_view series, Point point) {
    recovered.writes.push_back({.series = std::string(series), .point = point});
  });
  return recovered;
}

std::vector<std::byte> read_file(const std::filesystem::path& path) {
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

std::vector<Write> sample_writes() {
  return {
      {
          .series = "pickering.u4.turbine.bearing_temp_c",
          .point = {.timestamp = 1'700'000'000'000, .value = 71.5},
      },
      {.series = "unit1.pressure_kpa", .point = {.timestamp = 1'699'999'999'000, .value = 101.3}},
      {
          .series = "pickering.u4.turbine.bearing_temp_c",
          .point = {.timestamp = 1'700'000'000'000, .value = 72.0},  // duplicate timestamp
      },
  };
}

class WalTest : public ::testing::Test {
 protected:
  [[nodiscard]] std::filesystem::path log_path() const { return dir_.path() / "wal.log"; }

 private:
  testing::TempDir dir_;
};

TEST_F(WalTest, RecoverCreatesAMissingLogWithOnlyAHeader) {
  const Recovered recovered = recover_all(log_path());

  EXPECT_TRUE(recovered.report.created);
  EXPECT_EQ(recovered.report.records_replayed, 0U);
  EXPECT_EQ(recovered.report.discarded_bytes, 0U);
  EXPECT_FALSE(recovered.report.discarded_copy.has_value());
  EXPECT_EQ(read_file(log_path()), encode_file_header());
}

TEST_F(WalTest, AppendedRecordsAreReplayedInOrder) {
  (void)recover_all(log_path());
  {
    Writer writer(log_path(), SyncMode::kEveryWrite);
    for (const Write& write : sample_writes()) {
      writer.append(write.series, write.point);
    }
  }
  const auto size_before = std::filesystem::file_size(log_path());

  const Recovered recovered = recover_all(log_path());

  EXPECT_FALSE(recovered.report.created);
  EXPECT_EQ(recovered.writes, sample_writes());
  EXPECT_EQ(recovered.report.records_replayed, 3U);
  EXPECT_EQ(recovered.report.stop_reason, StopReason::kEndOfLog);
  EXPECT_FALSE(recovered.report.discarded_copy.has_value());
  EXPECT_EQ(std::filesystem::file_size(log_path()), size_before);  // nothing was cut
}

TEST_F(WalTest, NoSyncModeWritesTheSameRecords) {
  (void)recover_all(log_path());
  {
    Writer writer(log_path(), SyncMode::kNone);
    EXPECT_EQ(writer.sync_mode(), SyncMode::kNone);
    for (const Write& write : sample_writes()) {
      writer.append(write.series, write.point);
    }
  }
  EXPECT_EQ(recover_all(log_path()).writes, sample_writes());
}

TEST_F(WalTest, AppendingAfterAReopenContinuesTheLog) {
  (void)recover_all(log_path());
  const auto writes = sample_writes();
  {
    Writer writer(log_path(), SyncMode::kEveryWrite);
    writer.append(writes.at(0).series, writes.at(0).point);
  }
  (void)recover_all(log_path());
  {
    Writer writer(log_path(), SyncMode::kEveryWrite);
    writer.append(writes.at(1).series, writes.at(1).point);
  }
  EXPECT_EQ(recover_all(log_path()).writes, (std::vector<Write>{writes.at(0), writes.at(1)}));
}

TEST_F(WalTest, InvalidInputWritesNothingAndTheWriterStaysUsable) {
  (void)recover_all(log_path());
  Writer writer(log_path(), SyncMode::kEveryWrite);
  const auto size_before = std::filesystem::file_size(log_path());

  EXPECT_THROW(writer.append("", {.timestamp = 1, .value = 1.0}), std::invalid_argument);
  EXPECT_EQ(std::filesystem::file_size(log_path()), size_before);

  writer.append("ok.series", {.timestamp = 1, .value = 1.0});
  EXPECT_EQ(recover_all(log_path()).report.records_replayed, 1U);
}

TEST_F(WalTest, WriterNeedsAnExistingLog) {
  EXPECT_THROW(Writer(log_path(), SyncMode::kEveryWrite), std::system_error);
}

}  // namespace
}  // namespace wattdb::wal
