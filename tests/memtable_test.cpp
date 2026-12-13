#include "wattdb/memtable.h"

#include "wattdb/validation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace wattdb {
namespace {

constexpr std::string_view kSeries = "pickering.u4.turbine.bearing_temp_c";
constexpr Timestamp kMin = std::numeric_limits<Timestamp>::min();
constexpr Timestamp kMax = std::numeric_limits<Timestamp>::max();

// All points of a series (the widest half-open range there is).
std::vector<Point> all_points(const Memtable& table, std::string_view series) {
  return table.range(series, kMin, kMax);
}

// ---------------------------------------------------------------------------
// Empty table and empty ranges
// ---------------------------------------------------------------------------

TEST(MemtableTest, NewTableIsEmpty) {
  const Memtable table;

  EXPECT_TRUE(table.empty());
  EXPECT_EQ(table.series_count(), 0U);
  EXPECT_EQ(table.point_count(), 0U);
  EXPECT_TRUE(all_points(table, kSeries).empty());
}

TEST(MemtableTest, UnknownSeriesGivesEmptyRange) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});

  EXPECT_TRUE(all_points(table, "pickering.u1.unknown").empty());
}

TEST(MemtableTest, StartEqualToEndGivesEmptyRange) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});

  EXPECT_TRUE(table.range(kSeries, 100, 100).empty());
}

TEST(MemtableTest, StartAfterEndGivesEmptyRange) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});

  EXPECT_TRUE(table.range(kSeries, 200, 50).empty());
}

TEST(MemtableTest, RangeBetweenPointsIsEmpty) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});
  table.insert(kSeries, {.timestamp = 200, .value = 2.0});

  EXPECT_TRUE(table.range(kSeries, 101, 200).empty());
}

TEST(MemtableTest, RangeBeforeFirstOrAfterLastPointIsEmpty) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});
  table.insert(kSeries, {.timestamp = 200, .value = 2.0});

  EXPECT_TRUE(table.range(kSeries, 0, 100).empty());
  EXPECT_TRUE(table.range(kSeries, 201, 1000).empty());
}

// ---------------------------------------------------------------------------
// Single point and range edges
// ---------------------------------------------------------------------------

TEST(MemtableTest, SinglePointIsReturned) {
  Memtable table;
  const Point point{.timestamp = 1'700'000'000'000, .value = 71.5};
  table.insert(kSeries, point);

  EXPECT_FALSE(table.empty());
  EXPECT_EQ(table.series_count(), 1U);
  EXPECT_EQ(table.point_count(), 1U);
  EXPECT_EQ(all_points(table, kSeries), std::vector<Point>{point});
}

TEST(MemtableTest, RangeIncludesStartAndExcludesEnd) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});

  EXPECT_EQ(table.range(kSeries, 100, 101).size(), 1U);  // start is inclusive
  EXPECT_TRUE(table.range(kSeries, 0, 100).empty());     // end is exclusive
}

TEST(MemtableTest, RangeReturnsOnlyPointsInsideWindow) {
  Memtable table;
  for (Timestamp ts = 0; ts < 10; ++ts) {
    table.insert(kSeries, {.timestamp = ts * 10, .value = static_cast<double>(ts)});
  }

  const std::vector<Point> expected{
      {.timestamp = 30, .value = 3.0},
      {.timestamp = 40, .value = 4.0},
      {.timestamp = 50, .value = 5.0},
  };
  EXPECT_EQ(table.range(kSeries, 25, 60), expected);
}

TEST(MemtableTest, AdjacentWindowsDoNotShareAPoint) {
  Memtable table;
  for (Timestamp ts = 0; ts < 120; ++ts) {
    table.insert(kSeries, {.timestamp = ts, .value = 0.0});
  }

  const auto first = table.range(kSeries, 0, 60);
  const auto second = table.range(kSeries, 60, 120);

  EXPECT_EQ(first.size() + second.size(), 120U);
  EXPECT_EQ(first.back().timestamp, 59);
  EXPECT_EQ(second.front().timestamp, 60);
}

// ---------------------------------------------------------------------------
// Out-of-order input
// ---------------------------------------------------------------------------

TEST(MemtableTest, OutOfOrderPointsAreReturnedSorted) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 30, .value = 3.0});
  table.insert(kSeries, {.timestamp = 10, .value = 1.0});  // goes to the front
  table.insert(kSeries, {.timestamp = 20, .value = 2.0});  // goes to the middle

  const std::vector<Point> expected{
      {.timestamp = 10, .value = 1.0},
      {.timestamp = 20, .value = 2.0},
      {.timestamp = 30, .value = 3.0},
  };
  EXPECT_EQ(all_points(table, kSeries), expected);
  EXPECT_EQ(table.point_count(), 3U);
}

TEST(MemtableTest, ReverseOrderInputIsReturnedSorted) {
  Memtable table;
  for (Timestamp ts = 100; ts > 0; --ts) {
    table.insert(kSeries, {.timestamp = ts, .value = static_cast<double>(ts)});
  }

  const auto points = all_points(table, kSeries);
  ASSERT_EQ(points.size(), 100U);
  EXPECT_TRUE(std::ranges::is_sorted(points, {}, &Point::timestamp));
  EXPECT_EQ(points.front().timestamp, 1);
  EXPECT_EQ(points.back().timestamp, 100);
}

// ---------------------------------------------------------------------------
// Duplicate timestamps: last write wins
// ---------------------------------------------------------------------------

TEST(MemtableTest, DuplicateOfLastPointReplacesValue) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 100, .value = 1.0});
  table.insert(kSeries, {.timestamp = 100, .value = 9.0});

  EXPECT_EQ(all_points(table, kSeries), (std::vector<Point>{{.timestamp = 100, .value = 9.0}}));
  EXPECT_EQ(table.point_count(), 1U);
}

TEST(MemtableTest, DuplicateInTheMiddleReplacesValue) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 10, .value = 1.0});
  table.insert(kSeries, {.timestamp = 20, .value = 2.0});
  table.insert(kSeries, {.timestamp = 30, .value = 3.0});
  table.insert(kSeries, {.timestamp = 20, .value = 22.0});

  const std::vector<Point> expected{
      {.timestamp = 10, .value = 1.0},
      {.timestamp = 20, .value = 22.0},
      {.timestamp = 30, .value = 3.0},
  };
  EXPECT_EQ(all_points(table, kSeries), expected);
  EXPECT_EQ(table.point_count(), 3U);
}

// ---------------------------------------------------------------------------
// Several series
// ---------------------------------------------------------------------------

TEST(MemtableTest, SeriesAreIndependent) {
  Memtable table;
  table.insert("unit1.temp", {.timestamp = 100, .value = 1.0});
  table.insert("unit2.temp", {.timestamp = 100, .value = 2.0});
  table.insert("unit2.temp", {.timestamp = 200, .value = 3.0});

  EXPECT_EQ(table.series_count(), 2U);
  EXPECT_EQ(table.point_count(), 3U);
  EXPECT_EQ(all_points(table, "unit1.temp"),
            (std::vector<Point>{{.timestamp = 100, .value = 1.0}}));
  EXPECT_EQ(all_points(table, "unit2.temp").size(), 2U);
}

TEST(MemtableTest, SeriesNameIsMatchedExactly) {
  Memtable table;
  table.insert("unit1.temp", {.timestamp = 100, .value = 1.0});

  // A view into a longer string: only the first 10 characters ("unit1.temp") count.
  const std::string longer = "unit1.temperature";
  EXPECT_EQ(all_points(table, std::string_view(longer).substr(0, 10)).size(), 1U);
  EXPECT_TRUE(all_points(table, longer).empty());
  EXPECT_TRUE(all_points(table, "Unit1.temp").empty());  // names are case-sensitive
}

// ---------------------------------------------------------------------------
// Timestamp extremes
// ---------------------------------------------------------------------------

TEST(MemtableTest, NegativeTimestampsBefore1970Work) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 5, .value = 2.0});
  table.insert(kSeries, {.timestamp = -5, .value = 1.0});

  EXPECT_EQ(table.range(kSeries, -10, 0), (std::vector<Point>{{.timestamp = -5, .value = 1.0}}));
}

TEST(MemtableTest, SmallestTimestampIsStoredAndFound) {
  Memtable table;
  table.insert(kSeries, {.timestamp = kMin, .value = 1.0});

  EXPECT_EQ(table.range(kSeries, kMin, kMin + 1).size(), 1U);
}

TEST(MemtableTest, LargestTimestampIsStoredButOutsideAnyHalfOpenRange) {
  // Known limit of [start, end): no `end` is larger than kMax, so a point at
  // exactly kMax can be stored but never returned by range(). Real data is
  // nowhere near it (kMax ms is about 292 million years after 1970).
  Memtable table;
  table.insert(kSeries, {.timestamp = kMax, .value = 1.0});
  table.insert(kSeries, {.timestamp = kMax - 1, .value = 2.0});

  EXPECT_EQ(table.point_count(), 2U);
  EXPECT_EQ(all_points(table, kSeries),
            (std::vector<Point>{{.timestamp = kMax - 1, .value = 2.0}}));
}

// ---------------------------------------------------------------------------
// Invalid input
// ---------------------------------------------------------------------------

TEST(MemtableTest, EmptySeriesNameIsRejected) {
  Memtable table;

  EXPECT_THROW(table.insert("", {.timestamp = 1, .value = 1.0}), std::invalid_argument);
  EXPECT_TRUE(table.empty());
  EXPECT_EQ(table.series_count(), 0U);
}

TEST(MemtableTest, SeriesNameLongerThanTheLimitIsRejected) {
  Memtable table;
  const std::string longest(kMaxSeriesNameBytes, 'x');
  const std::string too_long(kMaxSeriesNameBytes + 1, 'x');

  table.insert(longest, {.timestamp = 1, .value = 1.0});
  EXPECT_THROW(table.insert(too_long, {.timestamp = 1, .value = 1.0}), std::invalid_argument);
  EXPECT_EQ(table.series_count(), 1U);
}

TEST(MemtableTest, NonFiniteValuesAreRejectedAndNothingIsStored) {
  Memtable table;
  table.insert(kSeries, {.timestamp = 1, .value = 1.0});

  for (const double bad : {
           std::numeric_limits<double>::quiet_NaN(),
           std::numeric_limits<double>::infinity(),
           -std::numeric_limits<double>::infinity(),
       }) {
    EXPECT_THROW(table.insert(kSeries, {.timestamp = 2, .value = bad}), std::invalid_argument);
    // A rejected duplicate must not overwrite the good value either.
    EXPECT_THROW(table.insert(kSeries, {.timestamp = 1, .value = bad}), std::invalid_argument);
    EXPECT_THROW(table.insert("new.series", {.timestamp = 1, .value = bad}), std::invalid_argument);
  }

  EXPECT_EQ(all_points(table, kSeries), (std::vector<Point>{{.timestamp = 1, .value = 1.0}}));
  EXPECT_EQ(table.series_count(), 1U);  // "new.series" was never created
  EXPECT_EQ(table.point_count(), 1U);
}

// ---------------------------------------------------------------------------
// Randomized comparison with a simple reference model
// ---------------------------------------------------------------------------

TEST(MemtableTest, MatchesReferenceModelForShuffledInputWithDuplicates) {
  // WHY: std::map<Timestamp, double> with `map[ts] = value` is obviously
  // sorted and obviously last-write-wins, so it serves as the expected answer.
  // A fixed seed makes every run identical, so a failure can be repeated.
  constexpr std::uint32_t kSeed = 20261211;
  constexpr int kInserts = 2000;
  constexpr Timestamp kTimeSpan = 500;  // small span -> many duplicates

  std::mt19937 rng(kSeed);  // NOLINT(bugprone-random-generator-seed): fixed on purpose, see WHY
  std::uniform_int_distribution<Timestamp> random_ts(0, kTimeSpan - 1);
  std::uniform_real_distribution<double> random_value(-50.0, 150.0);

  Memtable table;
  std::map<Timestamp, double> model;
  for (int i = 0; i < kInserts; ++i) {
    const Point point{.timestamp = random_ts(rng), .value = random_value(rng)};
    table.insert(kSeries, point);
    model[point.timestamp] = point.value;
  }

  ASSERT_EQ(table.point_count(), model.size());

  // Check many random windows, not only the full range.
  for (int i = 0; i < 200; ++i) {
    Timestamp start = random_ts(rng);
    Timestamp end = random_ts(rng);
    if (start > end) {
      std::swap(start, end);
    }
    std::vector<Point> expected;
    for (auto it = model.lower_bound(start); it != model.end() && it->first < end; ++it) {
      expected.push_back({.timestamp = it->first, .value = it->second});
    }
    ASSERT_EQ(table.range(kSeries, start, end), expected)
        << "window [" << start << ", " << end << ")";
  }
}

}  // namespace
}  // namespace wattdb
