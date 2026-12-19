#include "streamfind/numeric_series.hpp"
#include "statistics.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

Baseline robust_baseline(const Vector &signal, double lambda, std::size_t iterations, double cutoff,
                         const std::function<bool()> &cancelled) {
    const auto n = signal.size();
    if (n < 3 || !std::isfinite(lambda) || lambda <= 0 || !iterations ||
        !std::isfinite(cutoff) || cutoff <= 0)
        throw std::invalid_argument("Invalid baseline settings or signal length");
    for (double v : signal) if (!std::isfinite(v)) throw std::invalid_argument("Nonfinite signal");
    // Store the three bands of lambda D^T D. The two lower bands are indexed by row.
    Vector diagonal(n, 0), first(n, 0), second(n, 0);
    constexpr double stencil[] = {1, -2, 1};
    for (std::size_t i = 0; i + 2 < n; ++i) {
        for (std::size_t j = 0; j < 3; ++j) diagonal[i+j] += lambda * stencil[j] * stencil[j];
        first[i+1] += -2 * lambda;
        first[i+2] += -2 * lambda;
        second[i+2] += lambda;
    }
    Vector weights(n, 1), d(n), a(n), b(n), solution(n), work(n), residual(n);
    Baseline result{{}, 0, 0, "iteration_limit"};
    for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
        if (cancelled && cancelled()) throw std::runtime_error("Baseline estimation cancelled");
        // Banded Cholesky factorization, followed by forward and backward substitution.
        for (std::size_t i = 0; i < n; ++i) {
            b[i] = i >= 2 ? second[i] / d[i-2] : 0;
            a[i] = i ? (first[i] - (i >= 2 ? b[i] * a[i-1] : 0)) / d[i-1] : 0;
            const auto pivot = diagonal[i] + weights[i] - a[i]*a[i] - b[i]*b[i];
            if (!(pivot > 0) || !std::isfinite(pivot)) throw std::runtime_error("Baseline factorization failed");
            d[i] = std::sqrt(pivot);
            work[i] = (weights[i]*signal[i] - (i ? a[i]*work[i-1] : 0) -
                       (i >= 2 ? b[i]*work[i-2] : 0)) / d[i];
        }
        for (std::size_t i = n; i-- > 0;) {
            solution[i] = (work[i] - (i+1 < n ? a[i+1]*solution[i+1] : 0) -
                           (i+2 < n ? b[i+2]*solution[i+2] : 0)) / d[i];
            if (!std::isfinite(solution[i])) throw std::runtime_error("Baseline solve failed");
            residual[i] = signal[i] - solution[i];
        }
        result.iterations = iteration + 1;
        const auto center = detail::median(residual);
        result.scale = 1.4826 * detail::mad(residual);
        if (result.scale < 1e-12) {
            result.stop_reason = "residual_scale";
            break;
        }
        for (std::size_t i = 0; i < n; ++i)
            weights[i] = std::min(1.0, cutoff / std::max(std::abs(residual[i] - center) / result.scale, 1e-12));
    }
    result.values = std::move(solution);
    return result;
}

} // namespace streamfind::numeric
