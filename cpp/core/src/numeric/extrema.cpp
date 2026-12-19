#include "streamfind/numeric_series.hpp"

#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

std::pair<double, double> paired_extremum(const Vector &x, const Vector &y, bool minimum) {
    if (x.empty() || x.size() != y.size())
        throw std::invalid_argument("Extremum requires nonempty paired arrays");
    std::size_t best = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
            throw std::invalid_argument("Extremum requires finite values");
        if (minimum ? y[i] < y[best] : y[i] > y[best]) best = i;
    }
    return {x[best], y[best]};
}

} // namespace streamfind::numeric
