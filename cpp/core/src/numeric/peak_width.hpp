#pragma once

#include "streamfind/numeric_series.hpp"
#include <utility>

namespace streamfind::numeric::detail {
std::pair<double, double> peak_width(const Vector &x, const Vector &detection,
                                    std::size_t peak, std::size_t left_base,
                                    std::size_t right_base, double prominence, double relative_height);
}
