#include "streamfind/numeric_series.hpp"
#include "integration.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace streamfind::numeric {

double integrate_interval(const Vector &x, const Vector &y, double left, double right) {
    if (x.size() < 2 || x.size() != y.size() || !std::isfinite(left) || !std::isfinite(right) ||
        left < x.front() || right > x.back() || right < left)
        throw std::invalid_argument("Invalid integration interval or arrays");
    for (std::size_t i = 0; i < x.size(); ++i)
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]) || (i && x[i] <= x[i-1]))
            throw std::invalid_argument("Integration requires finite ordered pairs");
    return detail::integrate_ordered(x, y, left, right);
}

double detail::integrate_ordered(const Vector &x, const Vector &y, double left, double right) {
    const auto at = [&](double coordinate) {
        auto it = std::upper_bound(x.begin(), x.end(), coordinate);
        if (it == x.end()) return y.back();
        const auto i = static_cast<std::size_t>(it - x.begin() - 1);
        return std::lerp(y[i], y[i+1], (coordinate-x[i]) / (x[i+1]-x[i]));
    };
    double area = 0, previous_x = left, previous_y = at(left);
    for (auto it = std::upper_bound(x.begin(), x.end(), left); it != x.end() && *it < right; ++it) {
        const auto i = static_cast<std::size_t>(it - x.begin());
        area += (x[i]-previous_x) * std::midpoint(previous_y, y[i]);
        previous_x = x[i];
        previous_y = y[i];
    }
    return area + (right-previous_x) * std::midpoint(previous_y, at(right));
}

} // namespace streamfind::numeric
