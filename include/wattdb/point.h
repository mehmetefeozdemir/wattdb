#pragma once

#include <cstdint>
#include <string_view>

namespace wattdb {

// Milliseconds since 1970-01-01 00:00:00 UTC (the Unix epoch).
// WHY: a 64-bit integer covers about 292 million years at millisecond
// precision, and integer timestamps compress well (delta-of-delta encoding).
using Timestamp = std::int64_t;

// One sensor reading: a value measured at a point in time.
struct Point {
  Timestamp timestamp = 0;
  double value = 0.0;

  // WHY: defaulted comparison compares both members, in order. Tests use it
  // to check whole points at once.
  friend bool operator==(const Point&, const Point&) = default;
};

// A point together with the series it belongs to: one entry of a batch write.
// `series` is a view, so the string it points to must stay alive until the
// batch has been written.
struct SeriesPoint {
  std::string_view series;
  Point point;
};

}  // namespace wattdb
