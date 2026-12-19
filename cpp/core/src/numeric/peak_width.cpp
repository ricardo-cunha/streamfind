#include "peak_width.hpp"

#include <cmath>

namespace streamfind::numeric::detail {

std::pair<double, double> peak_width(const Vector &x, const Vector &s, std::size_t peak,
                                    std::size_t left_base, std::size_t right_base,
                                    double prominence, double relative_height) {
    const auto level = s[peak] - prominence * relative_height;
    auto left = peak, right = peak;
    while (left > left_base && s[left] > level) --left;
    while (right < right_base && s[right] > level) ++right;
    const double lx = left < peak && s[left] < level
        ? std::lerp(x[left], x[left+1], (level-s[left])/(s[left+1]-s[left])) : x[left];
    const double rx = right > peak && s[right] < level
        ? std::lerp(x[right-1], x[right], (level-s[right-1])/(s[right]-s[right-1])) : x[right];
    return {lx, rx};
}

} // namespace streamfind::numeric::detail
