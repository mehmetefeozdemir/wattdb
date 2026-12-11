#include "wattdb/point.h"

#include <gtest/gtest.h>

#include <type_traits>

namespace wattdb {
namespace {

TEST(PointTest, DefaultPointIsZero) {
  const Point point;

  EXPECT_EQ(point.timestamp, 0);
  EXPECT_EQ(point.value, 0.0);
}

TEST(PointTest, EqualWhenTimestampAndValueMatch) {
  const Point a{.timestamp = 1'700'000'000'000, .value = 71.5};
  const Point b{.timestamp = 1'700'000'000'000, .value = 71.5};

  EXPECT_EQ(a, b);
}

TEST(PointTest, NotEqualWhenEitherFieldDiffers) {
  const Point base{.timestamp = 1000, .value = 1.0};

  EXPECT_NE(base, (Point{.timestamp = 1001, .value = 1.0}));
  EXPECT_NE(base, (Point{.timestamp = 1000, .value = 1.5}));
}

TEST(PointTest, IsSmallAndTriviallyCopyable) {
  // WHY: the memtable stores points by value in large arrays, so a Point
  // must stay 16 bytes and copyable with a plain memory copy.
  static_assert(std::is_trivially_copyable_v<Point>);
  static_assert(sizeof(Point) == 16);
  SUCCEED();
}

}  // namespace
}  // namespace wattdb
