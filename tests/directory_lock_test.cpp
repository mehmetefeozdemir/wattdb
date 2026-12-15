#include "wattdb/directory_lock.h"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "child_process.h"
#include "file_util.h"
#include "temp_dir.h"
#include "wattdb/engine.h"

namespace wattdb {
namespace {

namespace fs = std::filesystem;
using testing::read_file;
using testing::side_files;

constexpr std::string_view kSeries = "pickering.u4.turbine.bearing_temp_c";

Point point_at(Timestamp ts) { return {.timestamp = ts, .value = static_cast<double>(ts) / 10.0}; }

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char c : text) {
    bytes.push_back(static_cast<std::byte>(c));
  }
  return bytes;
}

std::string own_process_text() { return "process " + std::to_string(::getpid()); }

// The message of the DirectoryLockedError that opening an Engine on `dir`
// throws, or "" if it does not throw.
std::string locked_error(const fs::path& dir) {
  try {
    const Engine engine(dir);
  } catch (const DirectoryLockedError& error) {
    return error.what();
  }
  return "";
}

bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

class DirectoryLockTest : public ::testing::Test {
 protected:
  [[nodiscard]] fs::path db_dir() const { return dir_.path() / "db"; }
  [[nodiscard]] fs::path lock_path() const { return db_dir() / DirectoryLock::kFileName; }
  [[nodiscard]] fs::path wal_path() const { return db_dir() / Engine::kWalFileName; }

 private:
  testing::TempDir dir_;
};

// ---------------------------------------------------------------------------
// Reading the process id (informational only)
// ---------------------------------------------------------------------------

TEST(ParseProcessIdTest, ValidNumbersAreRead) {
  EXPECT_EQ(parse_process_id("4711"), 4711);
  EXPECT_EQ(parse_process_id("4711\n"), 4711);
  EXPECT_EQ(parse_process_id("1"), 1);
}

TEST(ParseProcessIdTest, AnythingElseIsNoProcessId) {
  for (const std::string_view text : {
           "",
           "\n",
           "\n\n",
           "0",
           "-5",
           "+5",
           " 12",
           "12 ",
           "12x",
           "abc",
           "12\n\n",
           "1.5",
           "99999999999999999999",
       }) {
    EXPECT_EQ(parse_process_id(text), std::nullopt) << "text '" << text << "'";
  }
}

// ---------------------------------------------------------------------------
// One Engine per directory
// ---------------------------------------------------------------------------

TEST_F(DirectoryLockTest, SecondEngineInTheSameProcessIsRefused) {
  Engine first(db_dir());
  first.write(kSeries, point_at(1));
  const auto log_size = fs::file_size(wal_path());

  const std::string message = locked_error(db_dir());

  EXPECT_TRUE(contains(message, "is already in use by another Engine")) << message;
  EXPECT_TRUE(contains(message, db_dir().string())) << message;
  EXPECT_TRUE(contains(message, own_process_text())) << message;
  EXPECT_EQ(fs::file_size(wal_path()), log_size);  // the second opener changed nothing
  first.write(kSeries, point_at(2));               // the first one still works
  EXPECT_EQ(first.memtable().point_count(), 2U);
}

TEST_F(DirectoryLockTest, SecondOpenFromAChildProcessIsRefused) {
  const Engine parent_engine(db_dir());
  const std::string parent_process = own_process_text();

  const int status = testing::run_in_child([&] {
    try {
      const Engine child_engine(db_dir());
      return 10;  // the child got the lock: wrong
    } catch (const DirectoryLockedError& error) {
      return contains(error.what(), parent_process) ? 0 : 11;
    }
  });

  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 0) << "10: child got the lock, 11: message without parent id";
}

TEST_F(DirectoryLockTest, LockIsReleasedWhenTheHolderIsKilled) {
  // A pipe is a one-way channel between processes: the child writes one byte
  // to say "I hold the lock", the parent waits for it.
  std::array<int, 2> pipe_fds{};
  ASSERT_EQ(::pipe(pipe_fds.data()), 0);
  posix::File read_end(pipe_fds.at(0));
  posix::File write_end(pipe_fds.at(1));

  const pid_t child = testing::start_child([&] {
    Engine engine(db_dir());
    for (int i = 1; i <= 10; ++i) {
      engine.write(kSeries, point_at(i));
    }
    const char ready = 'x';
    if (::write(write_end.fd(), &ready, 1) != 1) {
      return 20;
    }
    while (true) {
      ::pause();  // hold the lock until the parent kills this process
    }
  });
  // WHY: close the parent's copy of the write end. If the child dies early,
  // read() then returns 0 instead of waiting forever.
  write_end = posix::File{};
  char ready = 0;
  const auto got = ::read(read_end.fd(), &ready, 1);

  ASSERT_EQ(got, 1) << "the child ended before it held the lock";
  EXPECT_FALSE(locked_error(db_dir()).empty());  // locked while the child lives
  ::kill(child, SIGKILL);
  const int status = testing::wait_for_child(child);
  ASSERT_TRUE(WIFSIGNALED(status));

  const Engine engine(db_dir());  // released by the operating system

  EXPECT_EQ(engine.recovery_report().points_replayed, 10U);
  EXPECT_TRUE(fs::exists(lock_path()));  // a leftover LOCK file is not a lock
}

TEST_F(DirectoryLockTest, ClosingTheEngineReleasesTheLock) {
  {
    const Engine first(db_dir());
  }

  const Engine second(db_dir());

  EXPECT_TRUE(fs::exists(lock_path()));
  EXPECT_EQ(read_file(lock_path()), bytes_of(std::to_string(::getpid()) + "\n"));
}

TEST_F(DirectoryLockTest, DifferentDirectoriesDoNotBlockEachOther) {
  const Engine first(db_dir() / "a");
  const Engine second(db_dir() / "b");

  EXPECT_TRUE(fs::exists(db_dir() / "a" / DirectoryLock::kFileName));
  EXPECT_TRUE(fs::exists(db_dir() / "b" / DirectoryLock::kFileName));
}

TEST_F(DirectoryLockTest, SecondOpenerDoesNotRecoverADamagedLog) {
  Engine first(db_dir());
  first.write(kSeries, point_at(1));
  {
    // Garbage at the end of the log, as if the first Engine were in the middle
    // of a write.
    std::ofstream out(wal_path(), std::ios::binary | std::ios::app);
    out << "half a record";
  }
  const std::vector<std::byte> log_before = read_file(wal_path());

  EXPECT_FALSE(locked_error(db_dir()).empty());

  EXPECT_EQ(read_file(wal_path()), log_before);  // not cut
  EXPECT_TRUE(side_files(db_dir()).empty());     // no side file
}

// ---------------------------------------------------------------------------
// The process id may be missing, invalid or stale
// ---------------------------------------------------------------------------

TEST_F(DirectoryLockTest, EmptyOrInvalidLockContentGivesAMessageWithoutAProcess) {
  const Engine holder(db_dir());

  for (const std::string_view content : {"", "garbage", "-1", "0", "4711 is me", "\n"}) {
    // WHY: replacing the file's text does not touch the lock; the lock belongs
    // to the holder's open file, not to what is written in it.
    testing::write_file(lock_path(), bytes_of(content));

    const std::string message = locked_error(db_dir());

    EXPECT_TRUE(contains(message, "is already in use by another Engine"))
        << "content '" << content << "': " << message;
    EXPECT_TRUE(contains(message, db_dir().string())) << "content '" << content << "'";
    EXPECT_FALSE(contains(message, "process")) << "content '" << content << "': " << message;
  }
}

TEST_F(DirectoryLockTest, StaleProcessIdIsOnlyReportedNeverTrusted) {
  // A LOCK file left behind by a process that is gone does not block.
  fs::create_directories(db_dir());
  testing::write_file(lock_path(), bytes_of("4711\n"));
  const Engine holder(db_dir());
  EXPECT_EQ(read_file(lock_path()), bytes_of(std::to_string(::getpid()) + "\n"));

  // While the directory is locked, whatever id LOCK holds is only reported.
  testing::write_file(lock_path(), bytes_of("4711\n"));
  const std::string message = locked_error(db_dir());

  EXPECT_TRUE(contains(message, "(LOCK names process 4711)")) << message;
}

}  // namespace
}  // namespace wattdb
