#include "streamfind/numeric_series.hpp"

#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

Vector interpolate(const Vector &x, const Vector &y, const Vector &grid) {
    if (x.size() < 2 || x.size() != y.size()) throw std::invalid_argument("Invalid interpolation lengths");
    for (std::size_t i = 0; i < x.size(); ++i)
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]) || (i && x[i] <= x[i-1]))
            throw std::invalid_argument("Interpolation requires finite, strictly ordered pairs");
    Vector result;
    result.reserve(grid.size());
    std::size_t left = 0;
    for (std::size_t i = 0; i < grid.size(); ++i) {
        const auto g = grid[i];
        if (!std::isfinite(g) || g < x.front() || g > x.back() || (i && g < grid[i-1]))
            throw std::invalid_argument("Grid must be ordered and inside the coordinate range");
        while (left + 2 < x.size() && x[left+1] < g) ++left;
        const auto fraction = (g - x[left]) / (x[left+1] - x[left]);
        result.push_back(std::lerp(y[left], y[left+1], fraction));
    }
    return result;
}

} // namespace streamfind::numeric
