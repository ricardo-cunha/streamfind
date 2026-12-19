#include "streamfind/numeric_series.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

std::optional<MeasurementSummary> summarize_measurements(const std::vector<std::optional<double>> &values) {
    std::size_t count = 0;
    double mean = 0, m2 = 0;
    for (const auto &value : values) {
        if (!value) continue;
        if (!std::isfinite(*value)) throw std::invalid_argument("Nonfinite measurement");
        ++count;
        const auto delta = *value - mean;
        mean += delta / static_cast<double>(count);
        m2 += delta * (*value - mean);
    }
    if (!count) return std::nullopt;
    MeasurementSummary result{count, mean, std::nullopt, std::nullopt};
    if (count > 1) {
        result.sd = std::sqrt(std::max(0.0, m2 / static_cast<double>(count - 1)));
        if (std::abs(mean) > 1e-12) result.rsd = 100 * *result.sd / std::abs(mean);
    }
    return result;
}

} // namespace streamfind::numeric
