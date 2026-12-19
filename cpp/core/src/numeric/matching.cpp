#include "streamfind/numeric_series.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace streamfind::numeric {

std::optional<Peak> match_peak(const std::vector<Peak> &peaks, double target, double tolerance) {
    if (!std::isfinite(target) || !std::isfinite(tolerance) || tolerance < 0)
        throw std::invalid_argument("Invalid peak target or tolerance");
    std::optional<Peak> best;
    double distance = std::numeric_limits<double>::infinity();
    for (const auto &peak : peaks) {
        const auto d = std::abs(peak.x - target);
        if (d <= tolerance && (d < distance || (d == distance && best &&
            (peak.sign > best->sign || (peak.sign == best->sign && peak.index < best->index))))) {
            best = peak;
            distance = d;
        }
    }
    return best;
}

} // namespace streamfind::numeric
