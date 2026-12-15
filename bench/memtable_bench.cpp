#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cases.h"
#include "harness.h"
#include "wattdb/memtable.h"

namespace wattdb::bench {
namespace {

constexpr int kPoints = 1'000'000;
constexpr int kRuns = 7;
constexpr int kWorstCaseRuns = 5;  // each worst-case run takes seconds
constexpr std::uint64_t kSeed = 42;
constexpr std::int64_t kAnywhere = 0;

struct InsertCase {
  std::string_view label;
  int late_every;         // every n-th point is late; 0 = none
  std::int64_t max_back;  // a late point lands at most this many in-order points back; kAnywhere
  int runs;
};

// The input for one insert case: kPoints points, of which every
// `late_every`-th is late. A late point gets a timestamp between two existing
// in-order points, chosen at random (fixed seed, so every run sees the same
// input), and never one that is already used, so every late point is a real
// insert in the middle of the series, not an overwrite.
std::vector<Point> make_insert_input(const InsertCase& c) {
  // WHY: a fixed seed on purpose, so every run gets exactly the same input.
  // NOLINTNEXTLINE(bugprone-random-generator-seed)
  std::mt19937_64 random(kSeed);
  std::uniform_int_distribution<Timestamp> offset(1, kStep - 1);
  std::unordered_set<Timestamp> used;
  std::vector<Point> points;
  points.reserve(kPoints);
  std::int64_t in_order = 0;  // in-order points so far
  for (int i = 1; i <= kPoints; ++i) {
    if (c.late_every > 0 && i % c.late_every == 0 && in_order >= 2) {
      const std::int64_t limit =
          c.max_back == kAnywhere ? in_order - 1 : std::min(c.max_back, in_order - 1);
      std::uniform_int_distribution<std::int64_t> back(1, limit);
      // Between in-order points (in_order - back - 1) and (in_order - back).
      const auto draw = [&] {
        return point_at(in_order - back(random) - 1).timestamp + offset(random);
      };
      Timestamp ts = draw();
      while (!used.insert(ts).second) {
        ts = draw();  // already used by an earlier late point: draw again
      }
      points.push_back({.timestamp = ts, .value = -1.0});
    } else {
      points.push_back(point_at(in_order));
      ++in_order;
    }
  }
  return points;
}

Stats measure_inserts(const std::vector<Point>& input, int runs) {
  return measure(runs, [&input] {
    Memtable table;
    const Stopwatch watch;
    for (const Point& point : input) {
      table.insert(kSeries, point);
    }
    const double seconds = watch.seconds();

    require(table.point_count() == input.size(), "memtable holds every inserted point");
    const auto all = table.range(kSeries, std::numeric_limits<Timestamp>::min(),
                                 std::numeric_limits<Timestamp>::max());
    require(all.size() == input.size(), "a full range query returns every point");
    require(std::ranges::is_sorted(all, {}, &Point::timestamp), "points are sorted");
    return seconds;
  });
}

void run_insert_cases() {
  // In order and the worst case first, next to each other (Efe's choice).
  const std::vector<InsertCase> cases = {
      {.label = "in order", .late_every = 0, .max_back = 0, .runs = kRuns},
      {
          .label = "WORST CASE: 1% late, anywhere in the series",
          .late_every = 100,
          .max_back = kAnywhere,
          .runs = kWorstCaseRuns,
      },
      {
          .label = "1% late, up to 1,000 points back",
          .late_every = 100,
          .max_back = 1000,
          .runs = kRuns,
      },
      {
          .label = "10% late, up to 1,000 points back",
          .late_every = 10,
          .max_back = 1000,
          .runs = kRuns,
      },
  };
  print_section("memtable insert, 1,000,000 points into one series");
  std::vector<double> medians;
  for (const InsertCase& c : cases) {
    const Stats stats = measure_inserts(make_insert_input(c), c.runs);
    print_row(c.label, kPoints, "points/s", stats);
    medians.push_back(stats.median);
  }
  std::cout << std::fixed << std::setprecision(1)
            << "   worst case vs in order: " << medians.at(1) / medians.at(0) << "x slower\n";
}

struct QueryCase {
  std::string_view label;
  std::int64_t window;  // points per query
  int queries;          // queries per run
};

void run_query_cases() {
  Memtable table;
  for (int i = 0; i < kPoints; ++i) {
    table.insert(kSeries, point_at(i));
  }
  const std::vector<QueryCase> cases = {
      {.label = "window of 100 points", .window = 100, .queries = 10'000},
      {.label = "window of 10,000 points", .window = 10'000, .queries = 1'000},
      {.label = "window of 1,000,000 points (whole series)", .window = kPoints, .queries = 20},
  };
  print_section("memtable range query, series with 1,000,000 points");
  for (const QueryCase& c : cases) {
    // WHY: a fixed seed on purpose, so every run gets exactly the same queries.
    // NOLINTNEXTLINE(bugprone-random-generator-seed)
    std::mt19937_64 random(kSeed);
    std::uniform_int_distribution<std::int64_t> first(0, kPoints - c.window);
    std::vector<std::int64_t> starts(static_cast<std::size_t>(c.queries));
    std::ranges::generate(starts, [&] { return first(random); });

    const Stats stats = measure(kRuns, [&] {
      std::uint64_t returned = 0;
      const Stopwatch watch;
      for (const std::int64_t s : starts) {
        returned +=
            table.range(kSeries, point_at(s).timestamp, point_at(s + c.window).timestamp).size();
      }
      const double seconds = watch.seconds();
      // WHY: also stops the compiler from dropping queries whose result is unused.
      require(std::cmp_equal(returned, c.queries * c.window),
              "every query returned its whole window");
      return seconds;
    });
    print_row(c.label, static_cast<std::uint64_t>(c.queries), "queries/s", stats);
    const double points_per_second =
        static_cast<double>(c.queries) * static_cast<double>(c.window) / stats.median;
    std::cout << "   = " << format_rate(points_per_second) << "points/s copied\n";
  }
}

}  // namespace

void run_memtable_benchmarks(const Config& /*config*/) {
  run_insert_cases();
  run_query_cases();
}

}  // namespace wattdb::bench
