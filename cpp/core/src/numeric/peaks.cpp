#include "streamfind/numeric_series.hpp"
#include "integration.hpp"
#include "peak_width.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace streamfind::numeric {

std::vector<Peak> detect_peaks(const Vector &x, const Vector &signal, double factor,
                               std::size_t distance, double relative_height) {
    if (x.size() != signal.size() || x.size() < 3 || !std::isfinite(factor) || factor < 0 ||
        !distance || !std::isfinite(relative_height) || relative_height <= 0 || relative_height > 1)
        throw std::invalid_argument("Invalid peak detection settings or lengths");
    for (std::size_t i = 0; i < x.size(); ++i)
        if (!std::isfinite(x[i]) || (i && x[i] <= x[i-1]))
            throw std::invalid_argument("Peak coordinates must be finite and strictly increasing");
    const double threshold = factor * estimate_noise(signal);
    std::vector<Peak> peaks;
    const auto n = x.size();
    for (int sign : {1, -1}) {
        Vector s(n);
        for (std::size_t i = 0; i < n; ++i) s[i] = sign * signal[i];
        std::vector<std::size_t> candidates;
        for (std::size_t i = 1; i + 1 < n;) {
            std::size_t end = i;
            while (end + 1 < n && s[end+1] == s[i]) ++end;
            if (end + 1 < n && s[i] > s[i-1] && s[end] > s[end+1])
                candidates.push_back(i + (end-i)/2);
            i = end + 1;
        }
        // Distance suppression prioritizes taller peaks, with ascending index for ties.
        auto priority = candidates;
        std::stable_sort(priority.begin(), priority.end(), [&](auto a, auto b) { return s[a] > s[b]; });
        std::vector<bool> suppressed(n, false), selected(n, false);
        for (auto i : priority) {
            if (suppressed[i]) continue;
            selected[i] = true;
            const auto lo = i >= distance - 1 ? i - (distance - 1) : 0;
            const auto hi = distance > n - i ? n : i + distance;
            for (auto j = lo; j < hi; ++j) suppressed[j] = true;
        }
        // Nearest strictly higher samples delimit each prominence search.
        std::vector<std::size_t> lower(n, 0), upper(n, n-1), stack;
        for (std::size_t i = 0; i < n; ++i) {
            while (!stack.empty() && s[stack.back()] <= s[i]) stack.pop_back();
            if (!stack.empty()) lower[i] = stack.back();
            stack.push_back(i);
        }
        stack.clear();
        for (std::size_t i = n; i-- > 0;) {
            while (!stack.empty() && s[stack.back()] <= s[i]) stack.pop_back();
            if (!stack.empty()) upper[i] = stack.back();
            stack.push_back(i);
        }
        for (auto i : candidates) {
            if (!selected[i]) continue;
            auto l = i, r = i;
            while (l > lower[i] && s[l-1] <= s[i]) --l;
            while (r < upper[i] && s[r+1] <= s[i]) ++r;
            auto lb = i, rb = i;
            for (auto j = i; j > l;) { --j; if (s[j] < s[lb]) lb = j; }
            for (auto j = i+1; j <= r; ++j) if (s[j] < s[rb]) rb = j;
            const auto prominence = s[i] - std::max(s[lb], s[rb]);
            if (!(prominence > 0) || prominence < threshold) continue;
            const auto [lx, rx] = detail::peak_width(x, s, i, lb, rb, prominence, relative_height);
            peaks.push_back({i, sign, x[i], signal[i], prominence, lx, rx,
                             detail::integrate_ordered(x, signal, lx, rx)});
        }
    }
    return peaks;
}

} // namespace streamfind::numeric
