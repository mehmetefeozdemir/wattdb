#include "wattdb/validation.h"

#include <cmath>
#include <stdexcept>

namespace wattdb {

void validate_write(std::string_view series, const Point& point) {
  if (series.empty()) {
    throw std::invalid_argument("series name must not be empty");
  }
  if (series.size() > kMaxSeriesNameBytes) {
    throw std::invalid_argument("series name must not be longer than 65535 bytes");
  }
  // WHY: NaN is not equal to itself and turns any later sum or average into
  // NaN, so one bad reading would poison min/max/avg queries.
  if (!std::isfinite(point.value)) {
    throw std::invalid_argument("point value must be a finite number");
  }
}

}  // namespace wattdb
