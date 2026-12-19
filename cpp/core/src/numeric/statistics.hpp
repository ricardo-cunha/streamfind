#pragma once

#include "streamfind/numeric_series.hpp"
#include <algorithm>
#include <numeric>

namespace streamfind::numeric::detail {

inline double median(Vector values) {
    const auto mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + mid, values.end());
    const double upper = values[mid];
    if (values.size() % 2) return upper;
    const double lower = *std::max_element(values.begin(), values.begin() + mid);
    return std::midpoint(lower, upper);
}

inline double mad(const Vector &values) {
    const double center = median(values);
    Vector deviations;
    deviations.reserve(values.size());
    for (double value : values) deviations.push_back(std::abs(value - center));
    return median(std::move(deviations));
}

} // namespace streamfind::numeric::detail
