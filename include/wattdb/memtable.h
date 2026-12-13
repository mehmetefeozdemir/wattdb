#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "wattdb/point.h"

namespace wattdb {

// In-memory table of recent points, grouped by series.
//
// Each series keeps its points sorted by timestamp, with at most one point
// per timestamp.
//
// Not thread-safe: callers must not use one Memtable from several threads
// at the same time without their own locking.
class Memtable {
 public:
  // Adds a point to a series, creating the series if needed.
  // - A point newer than the series' last point is appended (fast path).
  // - An older point is inserted at its sorted position.
  // - A point with a timestamp that already exists replaces that point's
  //   value (last write wins).
  // Throws std::invalid_argument for invalid input (see validate_write):
  // an empty or too long series name, or a NaN or infinite value.
  void insert(std::string_view series, Point point);

  // Returns the points of `series` with start <= timestamp < end, sorted by
  // timestamp. Returns an empty vector if the series does not exist or if
  // start >= end.
  [[nodiscard]] std::vector<Point> range(std::string_view series, Timestamp start,
                                         Timestamp end) const;

  [[nodiscard]] std::size_t series_count() const noexcept { return series_.size(); }
  [[nodiscard]] std::size_t point_count() const noexcept { return point_count_; }
  [[nodiscard]] bool empty() const noexcept { return point_count_ == 0; }

 private:
  // WHY: a "transparent" hash lets find() take a std::string_view directly.
  // Without it, every lookup would first copy the name into a new std::string.
  struct SeriesNameHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view name) const noexcept {
      return std::hash<std::string_view>{}(name);
    }
  };

  std::unordered_map<std::string, std::vector<Point>, SeriesNameHash, std::equal_to<>> series_;
  std::size_t point_count_ = 0;
};

}  // namespace wattdb
