#include "wattdb/directory_lock.h"

#include <fcntl.h>
#include <unistd.h>

#include <cctype>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

namespace wattdb {
namespace {

std::string error_message(const std::filesystem::path& directory,
                          std::optional<std::int64_t> holder) {
  std::string message =
      "data directory " + directory.string() + " is already in use by another Engine";
  if (holder) {
    message += " (LOCK names process " + std::to_string(*holder) + ")";
  }
  return message;
}

// The process id the current holder wrote into LOCK, if it can be read.
// WHY: reading is only for the error message, so a read error must not hide
// the real problem (the directory is locked); it just means "no id".
std::optional<std::int64_t> read_holder(const posix::File& file) {
  try {
    const std::vector<std::byte> bytes = posix::read_all(file);
    std::string text;
    text.reserve(bytes.size());
    for (const std::byte b : bytes) {
      text.push_back(static_cast<char>(b));
    }
    return parse_process_id(text);
  } catch (const std::system_error&) {
    return std::nullopt;
  }
}

// Replaces the contents of LOCK with this process's id and a newline.
// Not synced: LOCK holds no data that must survive a power loss.
void write_own_process_id(const posix::File& file) {
  const std::string text = std::to_string(::getpid()) + "\n";
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char c : text) {
    bytes.push_back(static_cast<std::byte>(c));
  }
  posix::truncate(file, 0);
  posix::write_all_at(file, bytes, 0);
}

}  // namespace

DirectoryLock::DirectoryLock(const std::filesystem::path& directory)
    : file_(posix::open_file(directory / kFileName, O_RDWR | O_CREAT)) {
  if (!posix::try_lock_exclusive(file_)) {
    throw DirectoryLockedError(error_message(directory, read_holder(file_)));
  }
  write_own_process_id(file_);
}

std::optional<std::int64_t> parse_process_id(std::string_view text) {
  if (text.ends_with('\n')) {
    text.remove_suffix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  std::int64_t value = 0;
  for (const char c : text) {
    if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
      return std::nullopt;
    }
    const std::int64_t digit = c - '0';
    // WHY: check before multiplying, so a very long number is rejected
    // instead of overflowing (signed overflow is undefined behaviour in C++).
    if (value > (kMax - digit) / 10) {
      return std::nullopt;
    }
    value = (value * 10) + digit;
  }
  if (value == 0) {
    return std::nullopt;
  }
  return value;
}

}  // namespace wattdb
