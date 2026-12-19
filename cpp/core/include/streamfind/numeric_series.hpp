#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace streamfind::numeric {

using Vector = std::vector<double>;
using Matrix = std::vector<Vector>;

struct PreparedPair { Vector x, y; std::vector<std::size_t> source_indices; std::size_t dropped; };
PreparedPair prepare_pair(const Vector &x, const Vector &y, std::size_t minimum, const std::string &duplicates);
Vector common_grid(const Matrix &coordinates);
Vector interpolate(const Vector &x, const Vector &y, const Vector &grid);
Matrix stack_rows(const Matrix &rows);
Matrix subtract_reference(const Matrix &values, const Vector &reference);
struct Summary { Vector mean; std::vector<std::optional<double>> sd; };
Summary summarize_rows(const Matrix &values);

struct Baseline { Vector values; std::size_t iterations; double scale; std::string stop_reason; };
Baseline robust_baseline(const Vector &signal, double lambda, std::size_t iterations, double cutoff,
                         const std::function<bool()> &cancelled = {});

struct Peak { std::size_t index; int sign; double x, height, prominence, left, right, area; };
double estimate_noise(const Vector &signal);
std::vector<Peak> detect_peaks(const Vector &x, const Vector &signal, double prominence_factor,
                               std::size_t distance, double relative_height);
std::optional<Peak> match_peak(const std::vector<Peak> &peaks, double target, double tolerance);
double integrate_interval(const Vector &x, const Vector &y, double left, double right);
std::optional<double> sample_sd(const Vector &values);
struct MeasurementSummary { std::size_t count; double mean; std::optional<double> sd, rsd; };
std::optional<MeasurementSummary> summarize_measurements(const std::vector<std::optional<double>> &values);

struct LinearFit { Vector coefficients, fitted, residuals; };
LinearFit fit_inverse_linear(const Vector &x, const Vector &y);
std::pair<double, double> paired_extremum(const Vector &x, const Vector &y, bool minimum);

} // namespace streamfind::numeric
