#pragma once

#include <cstddef>
#include <string_view>

#include "wattdb/point.h"

namespace wattdb {

// Longest allowed series name, in bytes.
// WHY: the write-ahead log stores the name length in 2 bytes (max 65,535).
inline constexpr std::size_t kMaxSeriesNameBytes = 65535;

// The input rules for every write, shared by the memtable and the WAL.
// Throws std::invalid_argument if the series name is empty or longer than
// kMaxSeriesNameBytes, or if the value is NaN or infinite.
void validate_write(std::string_view series, const Point& point);

}  // namespace wattdb
