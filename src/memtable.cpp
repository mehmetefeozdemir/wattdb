#include "wattdb/memtable.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace wattdb {
namespace {

// First point in `points` (sorted by timestamp) whose timestamp is >= `ts`,
// or points.end() if there is none. Binary search: O(log n).
template <typename Iterator>
Iterator first_at_or_after(Iterator first, Iterator last, Timestamp ts) {
  return std::lower_bound(first, last, ts,
                          [](const Point& p, Timestamp t) { return p.timestamp < t; });
}

void validate(std::string_view series, const Point& point) {
  if (series.empty()) {
    throw std::invalid_argument("series name must not be empty");
  }
  // WHY: NaN is not equal to itself and turns any later sum or average into
  // NaN, so one bad reading would poison min/max/avg queries.
  if (!std::isfinite(point.value)) {
    throw std::invalid_argument("point value must be a finite number");
  }
}

}  // namespace

void Memtable::insert(std::string_view series, Point point) {
  validate(series, point);

  auto it = series_.find(series);
  if (it == series_.end()) {
    it = series_.emplace(std::string(series), std::vector<Point>{}).first;
  }
  std::vector<Point>& points = it->second;

  // WHY: sensors almost always send readings in time order, so the common
  // case is a plain append at the end without any search.
  if (points.empty() || points.back().timestamp < point.timestamp) {
    points.push_back(point);
    ++point_count_;
    return;
  }

  auto pos = first_at_or_after(points.begin(), points.end(), point.timestamp);
  if (pos != points.end() && pos->timestamp == point.timestamp) {
    pos->value = point.value;  // duplicate timestamp: last write wins
    return;
  }
  points.insert(pos, point);  // out-of-order: shifts the later points right
  ++point_count_;
}

std::vector<Point> Memtable::range(std::string_view series, Timestamp start, Timestamp end) const {
  if (start >= end) {
    return {};
  }
  const auto it = series_.find(series);
  if (it == series_.end()) {
    return {};
  }
  const std::vector<Point>& points = it->second;

  const auto first = first_at_or_after(points.begin(), points.end(), start);
  const auto last = first_at_or_after(first, points.end(), end);
  // WHY: return a copy, not a view into the vector. A later insert can move
  // the vector's memory, which would leave a view pointing at freed memory.
  return {first, last};
}

}  // namespace wattdb
