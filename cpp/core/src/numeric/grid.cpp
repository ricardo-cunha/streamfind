#include "streamfind/numeric_series.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

Vector common_grid(const Matrix &coordinates) {
    if (coordinates.empty()) throw std::invalid_argument("At least one coordinate array is required");
    double low = -INFINITY, high = INFINITY;
    std::size_t count = coordinates.front().size();
    for (const auto &x : coordinates) {
        if (x.size() < 2) throw std::invalid_argument("Coordinate arrays require at least two points");
        for (std::size_t i = 0; i < x.size(); ++i)
            if (!std::isfinite(x[i]) || (i && x[i] <= x[i-1]))
                throw std::invalid_argument("Coordinates must be finite and strictly increasing");
        low = std::max(low, x.front());
        high = std::min(high, x.back());
        count = std::min(count, x.size());
    }
    if (!(high > low)) throw std::invalid_argument("Coordinate ranges have no positive intersection");
    Vector grid(count);
    for (std::size_t i = 0; i < count; ++i)
        grid[i] = std::lerp(low, high, static_cast<double>(i) / static_cast<double>(count - 1));
    for (std::size_t i = 1; i < count; ++i)
        if (!(grid[i] > grid[i-1])) throw std::invalid_argument("Grid precision is insufficient");
    return grid;
}

} // namespace streamfind::numeric
