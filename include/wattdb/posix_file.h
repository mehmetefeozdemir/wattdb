#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

// Small wrappers around the POSIX file calls (Linux and macOS).
// Every function throws std::system_error when the operating system reports
// an error, and retries calls that were interrupted by a signal (EINTR).
namespace wattdb::posix {

// Owns an open file descriptor (the operating system's number for an open
// file) and closes it when destroyed. Movable, not copyable.
class File {
 public:
  File() noexcept = default;
  explicit File(int fd) noexcept : fd_(fd) {}
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  File(File&& other) noexcept;
  File& operator=(File&& other) noexcept;
  ~File();

  [[nodiscard]] int fd() const noexcept { return fd_; }
  [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

// Opens `path` with open(2) flags such as O_RDWR or O_CREAT.
// New files get permissions 0644 (owner read/write, others read).
File open_file(const std::filesystem::path& path, int flags);

// Like open_file, but returns a closed File if `path` does not exist.
File open_if_exists(const std::filesystem::path& path, int flags);

// Reads the whole file, from offset 0 to the end.
std::vector<std::byte> read_all(const File& file);

// Writes every byte at the current position; loops on short writes.
void write_all(const File& file, std::span<const std::byte> data);

// Writes every byte starting at `offset`; loops on short writes.
void write_all_at(const File& file, std::span<const std::byte> data, std::uint64_t offset);

// Sets the file length to `size` bytes (shortens it if it is longer).
void truncate(const File& file, std::uint64_t size);

// Forces the file's data from the operating system's memory to the disk.
void sync(const File& file);

// Tries to take an exclusive flock() lock on the file without waiting.
// Returns false if another open of the file (in this or another process)
// already holds it. The lock is released when the file is closed or the
// process ends.
[[nodiscard]] bool try_lock_exclusive(const File& file);

// Forces a directory's list of names to the disk, so a newly created file
// in it still exists after a power loss.
void sync_directory(const std::filesystem::path& dir);

}  // namespace wattdb::posix
