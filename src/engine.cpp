#include "wattdb/engine.h"

#include "wattdb/posix_file.h"

namespace wattdb {
namespace {

// Creates `directory` if it does not exist and returns the log path in it.
std::filesystem::path prepare_directory(const std::filesystem::path& directory) {
  if (std::filesystem::create_directories(directory)) {
    // WHY: the new directory's name lives in its parent directory; sync the
    // parent so the directory (and the log inside it) survives a power loss.
    const auto parent = directory.parent_path();
    posix::sync_directory(parent.empty() ? std::filesystem::path(".") : parent);
  }
  return directory / Engine::kWalFileName;
}

}  // namespace

Engine::Engine(const std::filesystem::path& directory, EngineOptions options)
    : wal_path_(prepare_directory(directory)),
      recovery_(wal::recover(wal_path_, [this](std::string_view series,
                                               Point point) { memtable_.insert(series, point); })),
      writer_(wal_path_, options.sync_mode) {}

void Engine::write(std::string_view series, Point point) {
  // WHY: log first. If the append (or its fsync) fails, it throws before the
  // memtable is touched, so memory never holds a point the log does not have.
  // The append also validates the input before writing anything.
  writer_.append(series, point);
  memtable_.insert(series, point);
}

std::vector<Point> Engine::range(std::string_view series, Timestamp start, Timestamp end) const {
  return memtable_.range(series, start, end);
}

}  // namespace wattdb
