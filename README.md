# wattdb

A small time-series storage engine in C++20, built for sensor data such as the
readings an industrial data historian collects (temperatures, pressures, power
output), each stored as a stream of timestamped values.

The storage engine is written from scratch as a learning project: an in-memory
table, a write-ahead log for crash recovery, compressed on-disk blocks and range
queries.

> **Disclaimer:** This is an independent personal project. It is not affiliated
> with, endorsed by, or connected to Ontario Power Generation (OPG) or any other
> utility. Series names such as `pickering.u4.turbine.bearing_temp_c` are only
> illustrative examples. **All data used in this project is simulated.** No
> real plant data is used or included.

## Status

Early development. What exists today:

- [x] Build setup (CMake, GoogleTest, sanitizers, clang-tidy, CI)
- [x] Data model: `Point` (timestamp + value)
- [x] In-memory table (memtable) for recent points
- [x] Write-ahead log (WAL) for crash recovery
- [ ] Compressed on-disk blocks (Gorilla-style timestamp and value compression)
- [ ] Range queries with min / max / avg and downsampling
- [ ] gRPC server and C# client SDK
- [x] Benchmarks for the memtable and the write-ahead log (see [Performance](#performance))
- [ ] Compression ratio benchmark (after the on-disk blocks)

## Data model

- **Point**: one reading, `{ timestamp, value }`. The timestamp is a 64-bit
  integer counting milliseconds since 1970-01-01 UTC; the value is a `double`.
- **Series**: one stream of points from one sensor, named by a string key such
  as `pickering.u4.turbine.bearing_temp_c`, kept sorted by timestamp.
  - A point older than the newest one is accepted and stored in its sorted place.
  - A second write with the same timestamp replaces the first (last write wins).

## Building

Supported platforms: **Linux and macOS only.** The storage engine uses POSIX file
calls (`open`, `fsync`, `ftruncate`, ...), so Windows is not supported.

A data directory must be on a local disk. Only one engine can open a directory
at a time; this is enforced with an `flock` lock on the file `LOCK`, which is
not reliable on network file systems such as NFS.

Requirements:

- A C++20 compiler: Clang 15+ (including Apple Clang) or GCC 12+
- CMake 3.24+
- Ninja
- Optional: clang-tidy and clang-format (LLVM 23 is used in CI)

GoogleTest is downloaded automatically during configure (pinned to v1.18.0).

On macOS (Homebrew):

```sh
brew install cmake ninja llvm
```

On Ubuntu / Debian:

```sh
sudo apt-get install cmake ninja-build g++
```

Build and run the tests:

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Available presets:

| Preset    | What it does                                                   |
|-----------|----------------------------------------------------------------|
| `debug`   | Debug build                                                    |
| `release` | Optimized build                                                |
| `asan`    | Debug build with AddressSanitizer and UndefinedBehaviorSanitizer |
| `tidy`    | Debug build that runs clang-tidy on every wattdb source file   |

Build output goes to `build/<preset>/`.

Check formatting:

```sh
clang-format --dry-run --Werror include/wattdb/*.h src/*.cpp tests/*.cpp tests/*.h bench/*.cpp bench/*.h
```

## Performance

Measured with the benchmark program in `bench/` on 2026-12-15, library code as of
commit `cd3a387`, Release build (Apple clang 21, `-O3 -DNDEBUG`), on a MacBook Air
M2 (16 GB RAM, internal SSD, 93 to 95% full), macOS 27.0.1. Two runs on the same day:
one on battery, one on AC power with the search indexer idle. Each number is the
median of 5 to 7 timed runs after one warm-up run; every run checks afterwards
that all points really arrived. The series name is 35 bytes long.

Numbers that depend only on the CPU and memory are from the AC-power run (they
moved by at most 20.2% between the two runs). Numbers with fsync are given as the
range of both runs, because they moved by up to 60% (see the caveats).

| What | Result |
|---|---|
| Memtable insert, points in order | 9.2 ns per point |
| Memtable insert, 1% late (up to 1,000 points back) | 11.3 ns per point |
| Memtable insert, 10% late (up to 1,000 points back) | 26.4 ns per point, 2.5 to 2.9 times the in-order time |
| Memtable insert, **worst case**: 1% late, anywhere in a 1M-point series | 681 ns per point, 64 to 74 times the in-order time |
| Range query on a 1M-point series: 100 / 10,000 / 1,000,000 points | 0.32 µs / 2.8 µs / 260 µs per query |
| `write()`, fsync on every write | 2.6 to 4.1 ms per write (245 to 391 writes per second) |
| `write()`, no fsync | 2.0 µs per write (about 500,000 writes per second) |
| `write_batch()`, fsync per batch, batches of 10 / 100 / 1,000 / 10,000 | 2.5–3.9 K / 25–38 K / 247–335 K / 1.9–2.4 M points per second |
| `write_batch()`, no fsync, batches of 10,000 | 17 million points per second |
| Reopen with 1M points in the log (warm page cache) | 135 ms from single records, 52 ms from batches of 1,000 |
| Log size per point | 62 bytes as single records, 16.0 bytes in batches of 1,000 or more |

With fsync, batches of 10,000 points write about 6,000 to 8,000 times more points
per second than single writes (1.9 M / 245 and 2.4 M / 391), and every batch is
on disk before `write_batch()` returns.

Caveats:

- One laptop, two runs on one day. These numbers describe this machine only.
- "fsync" is macOS `F_FULLFSYNC`, which also empties the SSD's own cache, on a
  consumer SSD that was 93 to 95% full. Its cost changed from about 2.6 ms to about
  4.1 ms between two runs a few minutes apart, for a reason the benchmark cannot
  show, and single fsync runs sometimes took up to 3 times the median. Linux
  (`fdatasync`) was not measured.
- "No fsync" survives a crash of the program, but not a power loss.
- Reopen times use a warm page cache (the log had just been written). A cold
  start that reads the log from disk was not measured.
- The memtable keeps each series in one sorted array. Points that arrive late
  anywhere in a large series are expensive (the worst-case line), and that cost
  grows with the size of the series.
- The laptop has no fan; long runs can be slowed down by thermal throttling.

Run the benchmark (about 1 to 2 minutes; it refuses to run in a non-optimized
build):

```sh
cmake --preset release
cmake --build --preset release
./build/release/bench/wattdb_bench              # or: --dir <directory on the disk to test>
```

## Project layout

```
include/wattdb/   public headers
src/              library sources
tests/            unit tests (GoogleTest)
bench/            benchmark program
```

## License

MIT. See [LICENSE](LICENSE).
