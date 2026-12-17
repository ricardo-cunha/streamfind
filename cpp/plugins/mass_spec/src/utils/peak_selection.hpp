#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace streamfind::mass_spec::quantification::detail
{
// The configured tolerance defines eligibility. A narrower scale within that
// window lets nearby peaks compete with taller, distant interference.
inline double peak_selection_score(double height, double area, double rt,
                                   std::optional<double> expected_rt, double rt_tolerance,
                                   bool qualifier_coelutes, std::optional<double> snr)
{
    const double signal = height > 0.0 ? height : std::max(area, 0.0);
    double score = std::log1p(signal);
    if (snr && std::isfinite(*snr))
        score += 0.5 * std::log1p(std::clamp(*snr, 0.0, 30.0));
    if (expected_rt && rt_tolerance > 0.0)
    {
        const double distance = (rt - *expected_rt) / (rt_tolerance / 3.0);
        score -= 0.5 * distance * distance;
    }
    if (qualifier_coelutes) score += 0.2;
    return score;
}

inline bool peak_intervals_coelute(double rt, double start, double end,
                                   double other_rt, double other_start, double other_end)
{
    return start <= other_rt && other_rt <= end && other_start <= rt && rt <= other_end;
}
}
