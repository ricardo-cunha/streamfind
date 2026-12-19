#include "streamfind/numeric_series.hpp"
#include "statistics.hpp"

#include <cmath>
#include <numeric>
#include <stdexcept>

namespace streamfind::numeric {

double estimate_noise(const Vector &signal) {
    if (signal.size() < 2) throw std::invalid_argument("Noise estimation requires two points");
    Vector differences;
    for (std::size_t i = 1; i < signal.size(); ++i) {
        if (!std::isfinite(signal[i]) || !std::isfinite(signal[i-1]))
            throw std::invalid_argument("Nonfinite signal");
        differences.push_back(signal[i] - signal[i-1]);
    }
    double noise = 1.4826 * detail::mad(differences) / std::sqrt(2.0);
    if (!(noise > 0) || !std::isfinite(noise)) {
        const auto mean = std::accumulate(differences.begin(), differences.end(), 0.0) / differences.size();
        double sum = 0;
        for (double d : differences) sum += (d - mean) * (d - mean);
        noise = std::sqrt(sum / differences.size() / 2);
    }
    if (!std::isfinite(noise)) throw std::overflow_error("Noise estimation overflow");
    return std::max(noise, 1e-12);
}

} // namespace streamfind::numeric
