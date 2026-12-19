#pragma once

#include "streamfind/numeric_series.hpp"

namespace streamfind::numeric::detail {
// Coordinates and bounds have already been validated by the caller.
double integrate_ordered(const Vector &x, const Vector &y, double left, double right);
}
