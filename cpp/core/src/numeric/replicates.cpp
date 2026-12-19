#include "streamfind/numeric_series.hpp"

#include <cmath>
#include <stdexcept>

namespace streamfind::numeric {

Matrix stack_rows(const Matrix &rows) {
    if (rows.empty() || rows.front().empty()) throw std::invalid_argument("Empty numeric matrix");
    for (const auto &row : rows) {
        if (row.size() != rows.front().size()) throw std::invalid_argument("Matrix rows have different lengths");
        for (double v : row) if (!std::isfinite(v)) throw std::invalid_argument("Nonfinite matrix value");
    }
    return rows;
}

Matrix subtract_reference(const Matrix &values, const Vector &reference) {
    auto result = stack_rows(values);
    if (reference.size() != result.front().size()) throw std::invalid_argument("Reference length mismatch");
    for (auto &row : result)
        for (std::size_t j = 0; j < row.size(); ++j) {
            if (!std::isfinite(reference[j])) throw std::invalid_argument("Nonfinite reference");
            row[j] -= reference[j];
            if (!std::isfinite(row[j])) throw std::overflow_error("Subtraction overflow");
        }
    return result;
}

Summary summarize_rows(const Matrix &values) {
    const auto rows = stack_rows(values);
    Summary result{Vector(rows.front().size(), 0), {}};
    Vector m2(rows.front().size(), 0);
    std::size_t n = 0;
    for (const auto &row : rows) {
        ++n;
        for (std::size_t j = 0; j < row.size(); ++j) {
            const auto delta = row[j] - result.mean[j];
            result.mean[j] += delta / static_cast<double>(n);
            m2[j] += delta * (row[j] - result.mean[j]);
        }
    }
    for (double v : m2)
        result.sd.push_back(n < 2 ? std::nullopt : std::optional<double>(std::sqrt(std::max(0.0, v / (n - 1)))));
    return result;
}

std::optional<double> sample_sd(const Vector &values) {
    if (values.empty()) return std::nullopt;
    Matrix rows;
    for (double v : values) rows.push_back({v});
    return summarize_rows(rows).sd.front();
}

} // namespace streamfind::numeric
