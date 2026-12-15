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
- [ ] Benchmarks (points per second, compression ratio)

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
clang-format --dry-run --Werror include/wattdb/*.h tests/*.cpp
```

## Project layout

```
include/wattdb/   public headers
src/              library sources
tests/            unit tests (GoogleTest)
```

## License

MIT. See [LICENSE](LICENSE).
