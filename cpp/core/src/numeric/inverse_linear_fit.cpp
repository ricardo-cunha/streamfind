#include "streamfind/numeric_series.hpp"

#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

LinearFit fit_inverse_linear(const Vector &x, const Vector &y) {
    if (x.size() != y.size() || x.size() < 3)
        throw std::invalid_argument("Inverse-linear fit requires at least three paired observations");
    const auto n = x.size();
    Matrix columns(3, Vector(n)), q(3, Vector(n)), r(3, Vector(3, 0));
    for (std::size_t i = 0; i < n; ++i) {
        if (!std::isfinite(x[i]) || x[i] <= 0 || !std::isfinite(y[i]))
            throw std::invalid_argument("Fit requires positive finite x and finite y");
        columns[0][i] = 1;
        columns[1][i] = 1 / x[i];
        columns[2][i] = x[i];
    }
    // Reorthogonalized modified Gram-Schmidt on the three design columns.
    for (std::size_t j = 0; j < 3; ++j) {
        auto v = columns[j];
        double original = 0;
        for (auto value : v) original = std::hypot(original, value);
        for (int pass = 0; pass < 2; ++pass) {
            for (std::size_t k = 0; k < j; ++k) {
                double dot = 0;
                for (std::size_t i = 0; i < n; ++i) dot += q[k][i] * v[i];
                r[k][j] += dot;
                for (std::size_t i = 0; i < n; ++i) v[i] -= dot * q[k][i];
            }
        }
        for (auto value : v) r[j][j] = std::hypot(r[j][j], value);
        if (!std::isfinite(r[j][j]) || r[j][j] <= original * 1e-12)
            throw std::invalid_argument("Inverse-linear fit has a rank-deficient design");
        for (std::size_t i = 0; i < n; ++i) q[j][i] = v[i] / r[j][j];
    }
    LinearFit result{Vector(3, 0), Vector(n), Vector(n)};
    for (std::size_t j = 3; j-- > 0;) {
        double value = 0;
        for (std::size_t i = 0; i < n; ++i) value += q[j][i] * y[i];
        for (std::size_t k = j + 1; k < 3; ++k) value -= r[j][k] * result.coefficients[k];
        result.coefficients[j] = value / r[j][j];
    }
    for (std::size_t i = 0; i < n; ++i) {
        result.fitted[i] = result.coefficients[0] + result.coefficients[1] / x[i] + result.coefficients[2] * x[i];
        result.residuals[i] = y[i] - result.fitted[i];
    }
    return result;
}

} // namespace streamfind::numeric
