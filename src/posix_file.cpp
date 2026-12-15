#include "wattdb/posix_file.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <system_error>
#include <utility>

namespace wattdb::posix {
namespace {

constexpr mode_t kNewFilePermissions = 0644;  // owner read/write, others read
constexpr std::size_t kReadChunkBytes = std::size_t{64} * 1024;

[[noreturn]] void throw_os_error(int error, const std::string& what) {
  throw std::system_error(error, std::generic_category(), what);
}

// Runs a system call again as long as it fails with EINTR ("interrupted by a
// signal before it could do anything"). Any other result is returned as is.
template <typename Call>
auto retry_on_eintr(Call call) {
  while (true) {
    const auto result = call();
    if (result >= 0 || errno != EINTR) {
      return result;
    }
  }
}

int open_raw(const std::filesystem::path& path, int flags) {
  // WHY: O_CLOEXEC closes the file automatically in child processes, so a
  // started program can never write to our log by accident.
  // NOLINTNEXTLINE(bugprone-signed-bitwise): POSIX defines open flags as int bit masks
  const int all_flags = flags | O_CLOEXEC;
  return retry_on_eintr([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open() is a C varargs function
    return ::open(path.c_str(), all_flags, kNewFilePermissions);
  });
}

// Syncs one file descriptor. `data_only` lets Linux skip saving metadata
// such as the last-modified time (fdatasync).
void sync_fd(int fd, bool data_only, const std::string& what) {
#ifdef __APPLE__
  (void)data_only;
  // WHY: on macOS, fsync() only hands the data to the drive, which may keep it
  // in its own cache. F_FULLFSYNC also asks the drive to empty that cache.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl() is a C varargs function
  if (retry_on_eintr([fd] { return ::fcntl(fd, F_FULLFSYNC); }) == 0) {
    return;
  }
  // WHY: some file systems (for example network drives) do not support
  // F_FULLFSYNC; plain fsync is the best they offer (SQLite does the same).
  const int result = retry_on_eintr([fd] { return ::fsync(fd); });
#else
  const int result =
      retry_on_eintr([fd, data_only] { return data_only ? ::fdatasync(fd) : ::fsync(fd); });
#endif
  if (result != 0) {
    throw_os_error(errno, what);
  }
}

}  // namespace

File::File(File&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

File& File::operator=(File&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

File::~File() {
  if (fd_ >= 0) {
    // WHY: errors from close() are ignored: a destructor must not throw, and
    // durability never depends on close(), only on the explicit sync() calls.
    ::close(fd_);
  }
}

File open_file(const std::filesystem::path& path, int flags) {
  const int fd = open_raw(path, flags);
  if (fd < 0) {
    throw_os_error(errno, "open " + path.string());
  }
  return File(fd);
}

File open_if_exists(const std::filesystem::path& path, int flags) {
  const int fd = open_raw(path, flags);
  if (fd < 0) {
    if (errno == ENOENT) {
      return File{};
    }
    throw_os_error(errno, "open " + path.string());
  }
  return File(fd);
}

std::vector<std::byte> read_all(const File& file) {
  std::vector<std::byte> data;
  std::vector<std::byte> chunk(kReadChunkBytes);
  off_t offset = 0;
  while (true) {
    const ssize_t n =
        retry_on_eintr([&] { return ::pread(file.fd(), chunk.data(), chunk.size(), offset); });
    if (n < 0) {
      throw_os_error(errno, "read");
    }
    if (n == 0) {
      return data;  // end of file
    }
    data.insert(data.end(), chunk.begin(), chunk.begin() + n);
    offset += n;
  }
}

void write_all(const File& file, std::span<const std::byte> data) {
  while (!data.empty()) {
    const ssize_t n = retry_on_eintr([&] { return ::write(file.fd(), data.data(), data.size()); });
    if (n < 0) {
      throw_os_error(errno, "write");
    }
    data = data.subspan(static_cast<std::size_t>(n));  // short write: continue with the rest
  }
}

void write_all_at(const File& file, std::span<const std::byte> data, std::uint64_t offset) {
  while (!data.empty()) {
    const ssize_t n = retry_on_eintr(
        [&] { return ::pwrite(file.fd(), data.data(), data.size(), static_cast<off_t>(offset)); });
    if (n < 0) {
      throw_os_error(errno, "write");
    }
    data = data.subspan(static_cast<std::size_t>(n));
    offset += static_cast<std::uint64_t>(n);
  }
}

void truncate(const File& file, std::uint64_t size) {
  if (retry_on_eintr([&] { return ::ftruncate(file.fd(), static_cast<off_t>(size)); }) != 0) {
    throw_os_error(errno, "truncate");
  }
}

void sync(const File& file) { sync_fd(file.fd(), /*data_only=*/true, "sync file"); }

bool try_lock_exclusive(const File& file) {
  // NOLINTNEXTLINE(bugprone-signed-bitwise): POSIX defines the flock() flags as int bit masks
  const int operation = LOCK_EX | LOCK_NB;
  if (retry_on_eintr([&] { return ::flock(file.fd(), operation); }) == 0) {
    return true;
  }
  if (errno == EWOULDBLOCK) {
    return false;
  }
  throw_os_error(errno, "flock");
}

void sync_directory(const std::filesystem::path& dir) {
  const File directory = open_file(dir, O_RDONLY | O_DIRECTORY);
  sync_fd(directory.fd(), /*data_only=*/false, "sync directory " + dir.string());
}

}  // namespace wattdb::posix
