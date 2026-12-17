#include "utils/chromatograms.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace streamfind::mass_spec::chromatograms::utils
{
double normalize_mz(const double value)
{
    if (!std::isfinite(value)) return 0.0;
    // Chromatogram transition metadata is method-level m/z, not a profile
    // spectrum. Two decimal places remove vendor/parser float noise while
    // retaining the precision used by the targeted transition methods.
    return std::round(value * 100.0) / 100.0;
}

// ─── Savitzky-Golay smoothing ───────────────────────────────────────────────

static std::vector<std::vector<double>> sg_coefficients(int window, int poly_order) {
    int half = window / 2;
    int n = window;
    int cols = poly_order + 1;

    std::vector<std::vector<double>> X(n, std::vector<double>(cols));
    for (int i = 0; i < n; ++i) {
        double x = static_cast<double>(i - half);
        double xp = 1.0;
        for (int j = 0; j < cols; ++j) { X[i][j] = xp; xp *= x; }
    }

    std::vector<std::vector<double>> xtx(cols, std::vector<double>(cols, 0.0));
    for (int i = 0; i < cols; ++i)
        for (int j = 0; j < cols; ++j)
            for (int k = 0; k < n; ++k)
                xtx[i][j] += X[k][i] * X[k][j];

    std::vector<std::vector<double>> inv(cols, std::vector<double>(cols, 0.0));
    for (int i = 0; i < cols; ++i) inv[i][i] = 1.0;
    for (int col = 0; col < cols; ++col) {
        int pivot = col;
        double maxval = std::abs(xtx[col][col]);
        for (int row = col + 1; row < cols; ++row)
            if (std::abs(xtx[row][col]) > maxval) { maxval = std::abs(xtx[row][col]); pivot = row; }
        if (maxval < 1e-15) continue;
        if (pivot != col) { std::swap(xtx[col], xtx[pivot]); std::swap(inv[col], inv[pivot]); }
        double div = xtx[col][col];
        for (int j = 0; j < cols; ++j) { xtx[col][j] /= div; inv[col][j] /= div; }
        for (int row = 0; row < cols; ++row) {
            if (row == col) continue;
            double factor = xtx[row][col];
            for (int j = 0; j < cols; ++j) { xtx[row][j] -= factor * xtx[col][j]; inv[row][j] -= factor * inv[col][j]; }
        }
    }

    std::vector<std::vector<double>> coeffs(3, std::vector<double>(n, 0.0));
    for (int d = 0; d < 3 && d < cols; ++d)
        for (int j = 0; j < n; ++j) {
            double val = 0.0;
            for (int k = 0; k < cols; ++k) val += X[j][k] * inv[k][d];
            coeffs[d][j] = val;
        }
    return coeffs;
}

void savitzky_golay_smooth(
    const std::vector<double> &input,
    std::vector<double> &smoothed,
    std::vector<double> &d1,
    std::vector<double> &d2,
    int window,
    int poly_order) {

    const std::size_t n = input.size();
    if (n < static_cast<std::size_t>(window)) {
        smoothed = input;
        d1.assign(n, 0.0);
        d2.assign(n, 0.0);
        return;
    }

    auto coeffs = sg_coefficients(window, poly_order);
    int half = window / 2;
    smoothed.resize(n); d1.resize(n); d2.resize(n);

    for (std::size_t i = 0; i < n; ++i) {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0;
        for (int j = 0; j < window; ++j) {
            std::size_t idx = i + j - half;
            if (idx >= n) continue;
            s0 += coeffs[0][j] * input[idx];
            s1 += coeffs[1][j] * input[idx];
            s2 += coeffs[2][j] * input[idx];
        }
        smoothed[i] = s0; d1[i] = s1; d2[i] = s2;
    }
}

// ─── Rolling-minimum baseline ────────────────────────────────────────────────

std::vector<double> rolling_min_baseline(
    const std::vector<double> &signal, int window) {
    const std::size_t n = signal.size();
    if (n == 0) return {};
    std::vector<double> baseline(n);
    for (std::size_t i = 0; i < n; ++i) {
        std::size_t lo = (i >= static_cast<std::size_t>(window)) ? i - window : 0;
        std::size_t hi = std::min(i + window, n - 1);
        double mn = signal[lo];
        for (std::size_t j = lo + 1; j <= hi; ++j)
            if (signal[j] < mn) mn = signal[j];
        baseline[i] = mn;
    }
    return baseline;
}

// ─── ALS baseline (Boels & Eilers, 2005) ──────────────────────────────────

std::vector<double> als_baseline(
    const std::vector<double> &signal,
    double lambda,
    double p,
    int max_iterations) {
  const std::size_t n = signal.size();
  if (n == 0) return {};

  std::vector<double> w(n, 1.0);
  std::vector<double> baseline(n);

  // Asymmetric least-squares baseline estimation (Boels & Eilers, 2005).
  // Minimises: sum(w_i * (signal_i - z_i)^2) + lambda * sum((z_{i+1} - z_i)^2)
  // D'D (second-difference penalty from first-difference D) is tridiagonal:
  //   diagonal: [1, 2, 2, ..., 2, 1]
  //   off-diagonal: [-1, -1, ..., -1]
  // Weights: w = p when signal > baseline (small weight → baseline stays below),
  //          w = (1-p) when signal <= baseline (large weight → baseline follows signal).
  // Lambda is auto-scaled by the signal range² so the user-supplied value works
  // across different signal magnitudes.

  double s_min = signal[0], s_max = signal[0];
  for (std::size_t i = 1; i < n; ++i) {
    if (signal[i] < s_min) s_min = signal[i];
    if (signal[i] > s_max) s_max = signal[i];
  }
  const double range = s_max - s_min;
  const double scaled_lambda = lambda * range * range > 0.0 ? lambda / (range * range) : lambda;

  for (int iter = 0; iter < max_iterations; ++iter) {
    std::vector<double> diag(n), upper(n), lower(n), rhs(n);
    for (std::size_t i = 0; i < n; ++i) {
      double d = 2.0 * scaled_lambda;
      if (i == 0 || i == n - 1) d = scaled_lambda;
      diag[i] = d + w[i];
      if (i + 1 < n) upper[i] = -scaled_lambda;
      if (i > 0) lower[i] = -scaled_lambda;
      rhs[i] = w[i] * signal[i];
    }
    // Thomas algorithm.
    std::vector<double> cp(n), dp(n);
    cp[0] = upper[0] / diag[0];
    dp[0] = rhs[0] / diag[0];
    for (std::size_t i = 1; i < n; ++i) {
      double denom = diag[i] - lower[i] * cp[i - 1];
      if (std::abs(denom) < 1e-30) denom = 1e-30;
      cp[i] = (i + 1 < n ? upper[i] : 0.0) / denom;
      dp[i] = (rhs[i] - lower[i] * dp[i - 1]) / denom;
    }
    baseline[n - 1] = dp[n - 1];
    for (int i = static_cast<int>(n) - 2; i >= 0; --i)
      baseline[i] = dp[i] - cp[i] * baseline[i + 1];

    for (std::size_t i = 0; i < n; ++i)
      w[i] = (signal[i] > baseline[i]) ? p : (1.0 - p);
  }
  return baseline;
}

// ─── Moving-average smoothing ──────────────────────────────────────────────

std::vector<double> moving_average_smooth(
    const std::vector<double> &signal,
    int window) {
  const std::size_t n = signal.size();
  if (n == 0 || window < 1) return signal;
  std::vector<double> smoothed(n);
  int half = window / 2;
  for (std::size_t i = 0; i < n; ++i) {
    std::size_t lo = (i >= static_cast<std::size_t>(half)) ? i - half : 0;
    std::size_t hi = std::min(i + half, n - 1);
    double sum = 0.0;
    for (std::size_t j = lo; j <= hi; ++j) sum += signal[j];
    smoothed[i] = sum / static_cast<double>(hi - lo + 1);
  }
  return smoothed;
}

// ─── Robust statistics ──────────────────────────────────────────────────────

double median_absolute_deviation(const std::vector<double> &values) {
    if (values.size() < 2) return 0.0;
    std::vector<double> sorted_values = values;
    std::sort(sorted_values.begin(), sorted_values.end());
    double median = sorted_values[sorted_values.size() / 2];
    std::vector<double> abs_dev(values.size());
    for (std::size_t i = 0; i < values.size(); ++i)
        abs_dev[i] = std::abs(values[i] - median);
    std::sort(abs_dev.begin(), abs_dev.end());
    return abs_dev[abs_dev.size() / 2] * 1.4826;
}

// ─── Trapezoidal integration ────────────────────────────────────────────────

double trapezoidal_area(const std::vector<double> &x, const std::vector<double> &y) {
    if (x.size() < 2) return 0.0;
    double area = 0.0;
    for (std::size_t i = 1; i < x.size(); ++i)
        area += (x[i] - x[i - 1]) * (y[i - 1] + y[i]) * 0.5;
    return area;
}

// ─── Linear interpolation ───────────────────────────────────────────────────

static double linear_interpolate(
    const std::vector<double> &x, const std::vector<double> &y, double target) {
    for (std::size_t i = 1; i < x.size(); ++i) {
        if (x[i - 1] <= target && target <= x[i]) {
            if (x[i] == x[i - 1]) return y[i - 1];
            double t = (target - x[i - 1]) / (x[i] - x[i - 1]);
            return y[i - 1] + t * (y[i] - y[i - 1]);
        }
    }
    return y.empty() ? 0.0 : y.back();
}

// ─── FWHM ───────────────────────────────────────────────────────────────────

double calculate_fwhm(
    const std::vector<double> &rt, const std::vector<double> &intensity,
    std::size_t apex_idx, double height) {
    const double half = height * 0.5;
    double left_rt = rt[apex_idx], right_rt = rt[apex_idx];

    for (std::size_t i = apex_idx; i > 0; --i)
        if (intensity[i - 1] <= half) { left_rt = linear_interpolate({rt[i - 1], rt[i]}, {intensity[i - 1], intensity[i]}, half); break; }
    for (std::size_t i = apex_idx; i + 1 < rt.size(); ++i)
        if (intensity[i + 1] <= half) { right_rt = linear_interpolate({rt[i], rt[i + 1]}, {intensity[i], intensity[i + 1]}, half); break; }

    double fwhm = right_rt - left_rt;
    if (fwhm > 0.0) return fwhm;

    const double sig_level = height * 0.607;
    left_rt = rt[apex_idx]; right_rt = rt[apex_idx];
    for (std::size_t i = apex_idx; i > 0; --i)
        if (intensity[i - 1] <= sig_level) { left_rt = linear_interpolate({rt[i - 1], rt[i]}, {intensity[i - 1], intensity[i]}, sig_level); break; }
    for (std::size_t i = apex_idx; i + 1 < rt.size(); ++i)
        if (intensity[i + 1] <= sig_level) { right_rt = linear_interpolate({rt[i], rt[i + 1]}, {intensity[i], intensity[i + 1]}, sig_level); break; }
    double sigma = (right_rt - left_rt) / 2.0;
    if (sigma <= 0.0) return 0.0;
    return 2.3548 * sigma;
}

// ─── Signal-to-noise (local peak-to-background ratio) ────────────────────────

static double percentile(std::vector<double> values, double fraction)
{
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const auto position = fraction * static_cast<double>(values.size() - 1);
    const auto lower = static_cast<std::size_t>(position);
    const auto upper = std::min(lower + 1, values.size() - 1);
    const auto weight = position - static_cast<double>(lower);
    return values[lower] + weight * (values[upper] - values[lower]);
}

double calculate_noise(
    const std::vector<double> &intensity, std::size_t start_idx, std::size_t end_idx) {
    if (intensity.empty() || start_idx >= intensity.size() || end_idx >= intensity.size() || start_idx > end_idx)
        return 0.0;

    // Estimate noise from local guard regions immediately outside the peak.
    // Scanning the complete trace makes an unrelated high-intensity peak turn
    // into the noise floor for a low-level transition.  The guard width scales
    // with the detected peak while remaining bounded for broad integrations.
    const auto peak_points = end_idx - start_idx + 1;
    const auto guard_points = std::clamp(peak_points * 2, std::size_t{10}, std::size_t{50});
    std::vector<double> background;
    const auto left_begin = start_idx > guard_points ? start_idx - guard_points : 0;
    for (std::size_t index = left_begin; index < start_idx; ++index)
        background.push_back(intensity[index]);
    const auto right_begin = end_idx + 1;
    const auto right_end = std::min(intensity.size(), right_begin + guard_points);
    for (std::size_t index = right_begin; index < right_end; ++index)
        background.push_back(intensity[index]);

    // Very short traces can leave only one side. Fall back to all outside
    // points, but retain the robust statistic rather than the global maximum.
    if (background.size() < 4) {
        background.clear();
        for (std::size_t index = 0; index < start_idx; ++index)
            background.push_back(intensity[index]);
        for (std::size_t index = end_idx + 1; index < intensity.size(); ++index)
            background.push_back(intensity[index]);
    }
    if (background.empty()) return 0.0;

    const auto background_median = percentile(background, 0.5);
    const auto background_mad = median_absolute_deviation(background);
    double noise = background_median + 3.0 * background_mad;
    if (noise <= 0.0) noise = percentile(background, 0.95);
    if (noise <= 0.0) noise = *std::max_element(background.begin(), background.end());
    return noise;
}

double calculate_snr(
    const std::vector<double> &intensity, std::size_t start_idx, std::size_t end_idx,
    double height) {
    const double noise = calculate_noise(intensity, start_idx, end_idx);
    return noise > 0.0 ? height / noise : 0.0;
}

// ─── Tailing factor ──────────────────────────────────────────────────────────

double calculate_tailing_factor(
    const std::vector<double> &rt, const std::vector<double> &intensity,
    std::size_t apex_idx, double rt_apex) {
    const double height = intensity[apex_idx];
    const double five_pct = height * 0.05;
    double t_left = rt.front(), t_right = rt.back();

    // Cap walk distance to 5× FWHM or 30s, whichever is larger.
    double fwhm_est = calculate_fwhm(rt, intensity, apex_idx, height);
    double max_dist = std::max(30.0, 5.0 * fwhm_est);

    for (std::size_t i = apex_idx; i > 0; --i) {
        if (rt_apex - rt[i - 1] > max_dist) break;
        if (intensity[i - 1] <= five_pct && intensity[i] > five_pct) {
            t_left = linear_interpolate({rt[i - 1], rt[i]}, {intensity[i - 1], intensity[i]}, five_pct); break; }
    }
    for (std::size_t i = apex_idx; i + 1 < rt.size(); ++i) {
        if (rt[i + 1] - rt_apex > max_dist) break;
        if (intensity[i + 1] <= five_pct && intensity[i] > five_pct) {
            t_right = linear_interpolate({rt[i], rt[i + 1]}, {intensity[i], intensity[i + 1]}, five_pct); break; }
    }

    double w_half = (t_right - t_left) * 0.5;
    if (w_half <= 0.0) return 1.0;
    double d2 = std::max(rt_apex - t_left, t_right - rt_apex);
    return (t_right - t_left) / (2.0 * d2);
}

// ─── Gaussian R² ─────────────────────────────────────────────────────────────

double calculate_gaussian_r2(
    const std::vector<double> &rt, const std::vector<double> &intensity,
    std::size_t start_idx, std::size_t end_idx, double apex_rt, double height) {
    if (end_idx <= start_idx + 2) return 0.0;

    const double sig_level = height * 0.607;
    std::size_t apex_local = start_idx;
    { double bv = 0.0;
      for (std::size_t i = start_idx; i <= end_idx && i < rt.size(); ++i)
          if (intensity[i] > bv) { bv = intensity[i]; apex_local = i; }
    }

    double left_sig = rt[apex_local], right_sig = rt[apex_local];
    for (std::size_t i = apex_local; i > start_idx; --i)
        if (intensity[i - 1] <= sig_level && intensity[i] > sig_level) {
            left_sig = linear_interpolate({rt[i - 1], rt[i]}, {intensity[i - 1], intensity[i]}, sig_level); break; }
    for (std::size_t i = apex_local; i < end_idx; ++i)
        if (intensity[i + 1] <= sig_level && intensity[i] > sig_level) {
            right_sig = linear_interpolate({rt[i], rt[i + 1]}, {intensity[i], intensity[i + 1]}, sig_level); break; }
    double sigma = (right_sig - left_sig) / 2.0;
    if (sigma <= 0.0) return 0.0;

    double ss_res = 0.0, ss_tot = 0.0, mean_int = 0.0;
    std::size_t count = 0;
    for (std::size_t i = start_idx; i <= end_idx && i < rt.size(); ++i) { mean_int += intensity[i]; ++count; }
    if (count > 0) mean_int /= count;

    for (std::size_t i = start_idx; i <= end_idx && i < rt.size(); ++i) {
        double predicted = height * std::exp(-0.5 * std::pow((rt[i] - apex_rt) / sigma, 2.0));
        ss_res += (intensity[i] - predicted) * (intensity[i] - predicted);
        ss_tot += (intensity[i] - mean_int) * (intensity[i] - mean_int);
    }
    if (ss_tot <= 0.0) return 0.0;
    return 1.0 - (ss_res / ss_tot);
}

// ─── Peak integration ──────────────────────────────────────────────────────

static double integrate_peak_area(
    const std::vector<double> &rt, const std::vector<double> &corrected,
    std::size_t start_idx, std::size_t end_idx) {
    double area = 0.0;
    for (std::size_t i = start_idx + 1; i <= end_idx && i < rt.size(); ++i) {
        double y = std::max(0.0, corrected[i]);
        double y_prev = std::max(0.0, corrected[i - 1]);
        area += (rt[i] - rt[i - 1]) * (y_prev + y) * 0.5;
    }
    return area;
}

// ─── Core peak detection algorithm ──────────────────────────────────────────
//
// Algorithm inspired by NTA find_features and literature:
// 1. SG smoothing + first/second derivative
// 2. Rolling-minimum baseline with running-median smoothing
// 3. Corrected signal = smoothed - baseline
// 4. Peak detection via local maxima with first-derivative sign change
// 5. Boundary extension: walk to baseline + 10% of peak height OR until
//    signal stops descending (valley detection)
// 6. Smart merging: merge when valley between peaks < 50% of smaller peak
// 7. Integration: ∫max(0, corrected) dt via trapezoidal rule

std::vector<Peak> find_peaks(
    const ChromatogramData &chrom,
    bool merge,
    double merge_distance,
    double min_peak_height,
    double min_peak_distance,
    double min_peak_width,
    double max_peak_width,
    double min_snr) {

    const auto &rt = chrom.rt;
    const auto &intensity = chrom.intensity;
    const auto &raw_intensity = chrom.raw_intensity.size() == chrom.rt.size()
        ? chrom.raw_intensity
        : chrom.intensity;
    const bool has_source_baseline = chrom.baseline.size() == chrom.rt.size();
    const std::size_t n = rt.size();
    if (n < 5) return {};

    // Step 1: SG smoothing + first/second derivative.
    std::vector<double> smoothed, d1, d2;
    int sg_window = std::min(11, static_cast<int>(n) | 1);
    if (sg_window < 5) sg_window = 5;
    if (sg_window % 2 == 0) ++sg_window;
    savitzky_golay_smooth(intensity, smoothed, d1, d2, sg_window, 2);

    // Step 2: Adaptive baseline.
    // Rolling-minimum with window=25 points (~1.1s) for good local accuracy.
    // Must be narrow enough to follow baseline changes between closely-spaced peaks.
    auto baseline = rolling_min_baseline(smoothed, 25);
    // Smooth baseline with running median to remove noise.
    {
        std::vector<double> smooth_bl(n);
        int half_w = 10;
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t lo = (i >= static_cast<std::size_t>(half_w)) ? i - half_w : 0;
            std::size_t hi = std::min(i + half_w, n - 1);
            std::vector<double> w(baseline.begin() + lo, baseline.begin() + hi + 1);
            std::sort(w.begin(), w.end());
            smooth_bl[i] = w[w.size() / 2];
        }
        baseline = smooth_bl;
    }
    // Savitzky-Golay smoothing can overshoot below zero in low-count regions.
    // A negative inferred baseline inflates the corrected noise floor and
    // delays boundary detection, so clamp this non-negative signal baseline.
    for (auto &value : baseline) value = std::max(0.0, value);

    // Step 3: Corrected signal = smoothed - baseline. Keep a parallel trace
    // corrected only by the input chromatogram's source baseline for candidate
    // resolution and boundary walks, so adaptive smoothing cannot erase a long
    // descending tail.
    std::vector<double> corrected(n);
    std::vector<double> resolution_signal(n);
    for (std::size_t i = 0; i < n; ++i) {
        corrected[i] = smoothed[i] - baseline[i];
        if (corrected[i] < 0.0) corrected[i] = 0.0;
        const double source_signal = raw_intensity[i];
        const double source_baseline = has_source_baseline ? chrom.baseline[i] : 0.0;
        resolution_signal[i] = std::max(0.0, source_signal - source_baseline);
    }

    double max_corrected = corrected.empty() ? 0.0 : *std::max_element(corrected.begin(), corrected.end());
    double max_resolution_signal = resolution_signal.empty() ? 0.0 :
        *std::max_element(resolution_signal.begin(), resolution_signal.end());
    const double resolution_signal_floor = percentile(resolution_signal, 0.10);

    // Step 4: Detect peaks using first-derivative zero crossings.
    // A peak apex is where d1 crosses from positive to negative.
    // This is more robust than looking at local maxima of corrected signal.
    struct RawPeak {
        std::size_t apex_idx = 0;
        std::size_t start_idx = 0;
        std::size_t end_idx = 0;
        double apex_rt = 0.0;
        double height = 0.0;
        std::size_t cluster_left_idx = 0;
        std::size_t cluster_right_idx = 0;
        bool merged = false;
    };

    std::vector<RawPeak> raw;

    const auto resolution_half_height_width_for = [&](const std::size_t peak_apex, const int direction) {
        const double half_height = resolution_signal[peak_apex] * 0.5;
        for (std::ptrdiff_t offset = direction;
             (direction < 0 && static_cast<std::ptrdiff_t>(peak_apex) + offset >= 0) ||
             (direction > 0 && peak_apex + static_cast<std::size_t>(offset) < n);
             offset += direction) {
            const auto index = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(peak_apex) + offset);
            if (std::abs(rt[index] - rt[peak_apex]) > max_peak_width) break;
            if (resolution_signal[index] <= half_height) return std::abs(rt[index] - rt[peak_apex]);
        }
        return 0.0;
    };

    // Walk outward from an apex to a sustained local-baseline threshold.
    // Reusing this for primary and supplemental candidates keeps their windows
    // consistent. The falling edge uses a lower threshold and longer
    // persistence than the rising edge so a tail can recover from brief gaps
    // and small trailing maxima without pulling the leading boundary outward.
    constexpr double boundary_height_fraction = 0.005;
    constexpr double leading_boundary_height_fraction = 0.02;
    constexpr double material_neighbor_height_fraction = 0.05;
    // A valley is considered resolving for merge decisions only when it falls
    // to 40% or less of
    // the smaller apex. This retains the shallow 808.19 calibrant signal as
    // one reported peak while preserving peaks with a clear trough.
    constexpr double resolved_valley_fraction = 0.40;
    const auto walk_to_base = [&](const std::size_t peak_apex, const int direction,
                                  const std::size_t ignored_apex) {
        const double local_step = std::max(
            rt[peak_apex] - rt[peak_apex - 1], rt[peak_apex + 1] - rt[peak_apex]);
        const double raw_peak_height = resolution_signal[peak_apex];
        const double half_height_width = resolution_half_height_width_for(peak_apex, direction);
        std::size_t current_cluster_left = peak_apex;
        std::size_t current_cluster_right = peak_apex;
        for (const auto &candidate : raw) {
            if (candidate.apex_idx == peak_apex) {
                current_cluster_left = candidate.cluster_left_idx;
                current_cluster_right = candidate.cluster_right_idx;
                break;
            }
        }
        // A chromatographic tail can remain well above baseline long after it
        // has fallen below half height. Let the falling flank walk to a
        // sustained baseline crossing, while reserving the leading support
        // within max_peak_width so the combined integration window respects
        // the configured maximum width.
        const double left_support = std::min(
            max_peak_width,
            std::max(2.0 * resolution_half_height_width_for(peak_apex, -1), 5.0 * local_step));
        double walk_limit = direction > 0
            ? std::max(local_step, max_peak_width - left_support)
            : left_support;

        // Do not walk through a neighboring material apex. A later valley
        // pass assigns the shared trough as the boundary between the peaks.
        for (const auto &neighbor : raw) {
            if (neighbor.apex_idx == peak_apex || neighbor.apex_idx == ignored_apex)
                continue;
            if ((direction > 0 && neighbor.cluster_left_idx <= current_cluster_right) ||
                (direction < 0 && neighbor.cluster_right_idx >= current_cluster_left))
                continue;

            const auto left_apex = direction > 0 ? current_cluster_right : neighbor.cluster_right_idx;
            const auto right_apex = direction > 0 ? neighbor.cluster_left_idx : current_cluster_left;
            if (left_apex > right_apex) continue;
            const double current_edge_height = resolution_signal[
                direction > 0 ? current_cluster_right : current_cluster_left];
            const double neighbor_edge_height = resolution_signal[
                direction > 0 ? neighbor.cluster_left_idx : neighbor.cluster_right_idx];
            if (neighbor_edge_height < current_edge_height * material_neighbor_height_fraction)
                continue;
            double valley_height = resolution_signal[left_apex];
            for (std::size_t point = left_apex; point <= right_apex; ++point)
                valley_height = std::min(valley_height, resolution_signal[point]);
            const double smaller_apex = std::min(current_edge_height, neighbor_edge_height);
            if (valley_height > smaller_apex * resolved_valley_fraction) continue;

            const double neighbor_edge_rt = rt[direction > 0 ? neighbor.cluster_left_idx : neighbor.cluster_right_idx];
            walk_limit = std::min(walk_limit, std::abs(neighbor_edge_rt - rt[peak_apex]));
        }

        // Estimate local background from the outer part of this flank, while
        // excluding the signal support of any neighboring material peak. A
        // close peak's shoulder must not raise this peak's stop threshold.
        const double leading_half_width = std::max(
            resolution_half_height_width_for(peak_apex, -1),
            resolution_half_height_width_for(peak_apex, 1));
        const double background_start = std::max(4.0 * leading_half_width, 6.0 * local_step);
        const double background_end = std::min(
            max_peak_width, std::max(8.0 * leading_half_width, 16.0 * local_step));
        std::vector<double> flank_background;
        for (std::ptrdiff_t offset = direction;
             (direction < 0 && static_cast<std::ptrdiff_t>(peak_apex) + offset >= 0) ||
             (direction > 0 && peak_apex + static_cast<std::size_t>(offset) < n);
             offset += direction) {
            const auto index = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(peak_apex) + offset);
            const double distance = std::abs(rt[index] - rt[peak_apex]);
            if (distance > background_end) break;
            if (distance < background_start) continue;

            bool inside_neighbor_support = false;
            for (const auto &neighbor : raw) {
                if (neighbor.apex_idx == peak_apex || neighbor.apex_idx == ignored_apex)
                    continue;
                if ((direction < 0 && neighbor.apex_idx >= peak_apex) ||
                    (direction > 0 && neighbor.apex_idx <= peak_apex))
                    continue;

                const double neighbor_half_width = std::max(
                    resolution_half_height_width_for(neighbor.apex_idx, -1),
                    resolution_half_height_width_for(neighbor.apex_idx, 1));
                const double neighbor_step = std::max(
                    rt[neighbor.apex_idx] - rt[neighbor.apex_idx - 1],
                    rt[neighbor.apex_idx + 1] - rt[neighbor.apex_idx]);
                const double neighbor_support = std::min(
                    max_peak_width,
                    std::max(8.0 * neighbor_half_width, 16.0 * neighbor_step));
                if (std::abs(rt[index] - rt[neighbor.apex_idx]) <= neighbor_support) {
                    inside_neighbor_support = true;
                    break;
                }
            }
            if (!inside_neighbor_support) flank_background.push_back(resolution_signal[index]);
        }
        const double local_background = flank_background.size() >= 4
            ? percentile(std::move(flank_background), 0.90)
            : resolution_signal_floor;
        const double relative_threshold = direction > 0
            ? boundary_height_fraction
            : leading_boundary_height_fraction;
        const std::size_t required_below_samples = direction > 0 ? 4 : 2;
        const double stop_threshold = local_background + raw_peak_height * relative_threshold;
        const double tail_trough_threshold = raw_peak_height * 0.05;
        const double tail_rebound_threshold = std::max(local_background, raw_peak_height * 0.02);

        std::size_t boundary = peak_apex;
        std::size_t first_below = peak_apex;
        std::size_t consecutive_below = 0;
        std::size_t tail_trough = peak_apex;
        double tail_trough_height = std::numeric_limits<double>::infinity();
        bool entered_low_tail = false;
        for (std::ptrdiff_t offset = direction;
             (direction < 0 && static_cast<std::ptrdiff_t>(peak_apex) + offset >= 0) ||
             (direction > 0 && peak_apex + static_cast<std::size_t>(offset) < n);
             offset += direction) {
            const auto index = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(peak_apex) + offset);
            if (std::abs(rt[index] - rt[peak_apex]) > walk_limit) break;
            const double value = resolution_signal[index];
            boundary = index;
            if (direction > 0) {
                if (value <= tail_trough_threshold) {
                    if (!entered_low_tail || value < tail_trough_height) {
                        tail_trough = index;
                        tail_trough_height = value;
                    }
                    entered_low_tail = true;
                } else if (entered_low_tail &&
                           value - tail_trough_height >= tail_rebound_threshold) {
                    // End a long integration at the low point before a
                    // material rebound. Shallow shoulders remain integrated
                    // because their intervening trough stays above 5% of the
                    // peak; baseline noise cannot chain the falling tail.
                    return tail_trough;
                }
            }
            if (value <= stop_threshold) {
                if (consecutive_below == 0) first_below = index;
                ++consecutive_below;
                if (consecutive_below >= required_below_samples) return first_below;
                continue;
            }
            consecutive_below = 0;
        }
        return consecutive_below > 0 ? first_below : boundary;
    };

    const auto merge_close_candidates = [&]() {
        if (!merge || raw.size() <= 1) return;
        std::vector<RawPeak> merged;
        merged.push_back(raw[0]);
        for (std::size_t i = 1; i < raw.size(); ++i) {
            auto &back = merged.back();
            const auto left_edge = back.cluster_right_idx;
            const auto right_edge = raw[i].cluster_left_idx;
            if (left_edge > right_edge) {
                merged.push_back(raw[i]);
                continue;
            }
            const double peak_distance = rt[raw[i].apex_idx] - rt[back.apex_idx];
            if (peak_distance <= merge_distance) {
                const double left_height = resolution_signal[back.apex_idx];
                const double right_height = resolution_signal[raw[i].apex_idx];
                const double larger_peak_height = std::max(left_height, right_height);
                const double smaller_peak_height = std::min(left_height, right_height);
                if (smaller_peak_height < larger_peak_height * boundary_height_fraction) {
                    // A sub-boundary-level fluctuation is part of the stronger
                    // peak; it must not chain its wider relative window into it.
                    const auto cluster_left = back.cluster_left_idx;
                    const auto boundary_start = back.start_idx;
                    if (raw[i].height > back.height) back = raw[i];
                    back.start_idx = boundary_start;
                    back.end_idx = raw[i].end_idx;
                    back.cluster_left_idx = cluster_left;
                    back.cluster_right_idx = raw[i].cluster_right_idx;
                    continue;
                }

                double valley_min = resolution_signal[left_edge];
                for (std::size_t j = left_edge; j <= right_edge && j < n; ++j)
                    valley_min = std::min(valley_min, resolution_signal[j]);
                if (valley_min > smaller_peak_height * resolved_valley_fraction) {
                    // A chain of low background wiggles must not extend a
                    // merged peak indefinitely. Only fold a shallow-valley
                    // shoulder into its representative when it remains at
                    // least 5% of that representative's measured apex.
                    if (right_height < resolution_signal[back.apex_idx] * material_neighbor_height_fraction)
                        continue;
                    back.merged = true;
                    // Shallow valley: represent this unresolved pair by its
                    // taller apex and recompute its boundaries below.
                    back.end_idx = raw[i].end_idx;
                    back.cluster_right_idx = raw[i].cluster_right_idx;
                    if (raw[i].height > back.height) {
                        back.apex_idx = raw[i].apex_idx;
                        back.apex_rt = raw[i].apex_rt;
                        back.height = raw[i].height;
                    }
                    continue;
                }
            }
            merged.push_back(raw[i]);
        }
        raw = std::move(merged);

    };

    // Find peaks via first-derivative sign changes (positive → negative).
    for (std::size_t i = 1; i + 1 < n; ++i) {
        // First derivative zero crossing: d1[i-1] > 0, d1[i] <= 0 (or d1[i+1] < 0).
        if (!(d1[i - 1] > 0.0 && d1[i] <= 0.0)) continue;

        // Refine the derivative crossing locally. An 11-scan search can cross
        // a real inter-peak trough and re-anchor a smaller peak to its taller
        // neighbor when the sampling interval is coarse.
        constexpr std::size_t apex_refinement_radius = 3;
        std::size_t apex = i;
        double best = corrected[i];
        for (std::size_t j = (i > apex_refinement_radius ? i - apex_refinement_radius : 0);
             j <= std::min(i + apex_refinement_radius, n - 1); ++j) {
            if (corrected[j] > best) { best = corrected[j]; apex = j; }
        }

        if (best < min_peak_height) continue;
        if (best < max_corrected * 0.005) continue;  // Skip peaks < 0.5% of max.

        const auto left = walk_to_base(apex, -1, n);
        const auto right = walk_to_base(apex, 1, n);

        raw.push_back({apex, left, right, rt[apex], corrected[apex], apex, apex});
    }

    if (raw.empty()) return {};

    // Step 5: Sort by retention time.
    std::sort(raw.begin(), raw.end(), [](const auto &a, const auto &b) { return a.apex_rt < b.apex_rt; });

    // The smoothed derivative can emit two apexes for one sampled peak when
    // noise shifts the zero crossing by a few scans. Remove those duplicates
    // independently of the user merge option: merge controls unresolved
    // neighboring peaks, while two candidates with overlapping half-height
    // support and no intervening valley are the same detected peak.
    {
        std::vector<RawPeak> unique_apices;
        unique_apices.reserve(raw.size());
        for (const auto &candidate : raw) {
            if (unique_apices.empty()) {
                unique_apices.push_back(candidate);
                continue;
            }

            auto &previous = unique_apices.back();
            const double distance = candidate.apex_rt - previous.apex_rt;
            const double scan_step = std::max(
                rt[previous.apex_idx + 1] - rt[previous.apex_idx],
                rt[candidate.apex_idx + 1] - rt[candidate.apex_idx]);
            const bool within_same_sampled_apex = distance <= 3.0 * scan_step;

            double valley_height = resolution_signal[previous.apex_idx];
            for (std::size_t point = previous.apex_idx;
                 point <= candidate.apex_idx && point < n; ++point)
                valley_height = std::min(valley_height, resolution_signal[point]);
            const double smaller_apex = std::min(
                resolution_signal[previous.apex_idx], resolution_signal[candidate.apex_idx]);
            const bool no_resolving_valley = valley_height > smaller_apex * resolved_valley_fraction;

            if (within_same_sampled_apex && no_resolving_valley) {
                if (resolution_signal[candidate.apex_idx] > resolution_signal[previous.apex_idx])
                    previous = candidate;
                continue;
            }
            unique_apices.push_back(candidate);
        }
        raw = std::move(unique_apices);
    }

    // Step 6: Minimum distance filter — keep taller peak when two are too close.
    {
        std::vector<RawPeak> filtered;
        for (const auto &pk : raw) {
            if (filtered.empty() || pk.apex_rt - filtered.back().apex_rt >= min_peak_distance) {
                filtered.push_back(pk);
            } else if (pk.height > filtered.back().height) {
                filtered.back() = pk;
            }
        }
        raw = std::move(filtered);
    }

    // Candidate detection is complete, so recalculate each flank with the
    // neighboring apexes available to mask their signal from background.
    for (auto &peak : raw) {
        peak.start_idx = walk_to_base(peak.apex_idx, -1, n);
        peak.end_idx = walk_to_base(peak.apex_idx, 1, n);
    }

    // Merge nearby candidates with shallow valleys in the measured signal.
    // The configured apex distance is a strict upper bound in retention-time
    // units; acquisition spacing does not extend it.
    merge_close_candidates();

    // Step 7b: Recover sampled raw-signal maxima hidden inside an over-wide
    // primary window. Smoothed local maxima on a falling shoulder can be false
    // apices; use the measured baseline-corrected samples and require a real
    // valley before splitting a covered window into separate peaks.
    {
        std::vector<bool> covered(n, false);
        for (const auto &rp : raw)
            for (std::size_t j = rp.start_idx; j <= rp.end_idx; ++j)
                covered[j] = true;

        std::vector<RawPeak> extra;
        for (std::size_t i = 2; i + 2 < n; ++i) {
            if (!(resolution_signal[i] > resolution_signal[i - 1] &&
                  resolution_signal[i] >= resolution_signal[i + 1])) continue;
            if (resolution_signal[i] < min_peak_height) continue;
            if (resolution_signal[i] < max_resolution_signal * 0.005) continue;

            bool covered_by_peak = false;
            bool distinct_from_covered_peak = false;
            for (const auto &existing : raw) {
                if (i < existing.start_idx || i > existing.end_idx) continue;
                covered_by_peak = true;
                const auto left = std::min(i, existing.apex_idx);
                const auto right = std::max(i, existing.apex_idx);
                double valley_height = resolution_signal[left];
                for (std::size_t point = left; point <= right; ++point)
                    valley_height = std::min(valley_height, resolution_signal[point]);
                const double smaller_apex = std::min(
                    resolution_signal[existing.apex_idx], resolution_signal[i]);
                const bool deep_valley = valley_height <= smaller_apex * resolved_valley_fraction;
                const double apex_distance = std::abs(rt[i] - rt[existing.apex_idx]);
                const double existing_half_width = std::max(
                    resolution_half_height_width_for(existing.apex_idx, -1),
                    resolution_half_height_width_for(existing.apex_idx, 1));
                const double candidate_half_width = std::max(
                    resolution_half_height_width_for(i, -1), resolution_half_height_width_for(i, 1));
                const bool separated_by_width = apex_distance >
                    0.5 * (existing_half_width + candidate_half_width);
                const double scan_step = std::max(
                    rt[existing.apex_idx + 1] - rt[existing.apex_idx],
                    rt[i + 1] - rt[i]);
                const bool separated_by_samples = apex_distance >= 4.0 * scan_step;
                const bool outside_merge_distance = apex_distance > merge_distance;
                if (deep_valley || (separated_by_samples &&
                    ((!merge) || (separated_by_width && outside_merge_distance)))) {
                    distinct_from_covered_peak = true;
                    break;
                }
            }
            if (covered_by_peak && !distinct_from_covered_peak && merge) continue;

            // Let the common valley and merge passes decide whether this raw
            // maximum is a separate peak; clipping to a broad smoothed window
            // can otherwise put the left boundary after its true apex.
            std::size_t left = walk_to_base(i, -1, n);
            std::size_t right = walk_to_base(i, 1, n);
            extra.push_back({i, left, right, rt[i], resolution_signal[i], i, i});
        }
        // Exact duplicates from the derivative detector are removed below.
        for (const auto &ep : extra) {
            bool duplicate_apex = false;
            for (const auto &rp : raw)
                if (ep.apex_idx == rp.apex_idx) { duplicate_apex = true; break; }
            if (!duplicate_apex) raw.push_back(ep);
        }
    }

    // The derivative detector and the supplemental local-maxima pass can
    // report the same apex independently.  Keep one candidate for an exact
    // apex duplicate; otherwise quantification sees two indistinguishable
    // transitions and reports an ambiguous peak.
    std::sort(raw.begin(), raw.end(), [](const RawPeak &left, const RawPeak &right) {
        if (left.apex_rt != right.apex_rt) return left.apex_rt < right.apex_rt;
        if (left.apex_idx != right.apex_idx) return left.apex_idx < right.apex_idx;
        if (left.height != right.height) return left.height > right.height;
        return (left.end_idx - left.start_idx) > (right.end_idx - right.start_idx);
    });
    std::vector<RawPeak> unique_raw;
    unique_raw.reserve(raw.size());
    for (const auto &candidate : raw) {
        if (!unique_raw.empty() &&
            (candidate.apex_idx == unique_raw.back().apex_idx ||
             std::abs(candidate.apex_rt - unique_raw.back().apex_rt) <= 1e-6)) {
            auto &kept = unique_raw.back();
            kept.start_idx = std::min(kept.start_idx, candidate.start_idx);
            kept.end_idx = std::max(kept.end_idx, candidate.end_idx);
            kept.height = std::max(kept.height, candidate.height);
            kept.cluster_left_idx = std::min(kept.cluster_left_idx, candidate.cluster_left_idx);
            kept.cluster_right_idx = std::max(kept.cluster_right_idx, candidate.cluster_right_idx);
            kept.start_idx = walk_to_base(kept.apex_idx, -1, n);
            kept.end_idx = walk_to_base(kept.apex_idx, 1, n);
            continue;
        }
        unique_raw.push_back(candidate);
    }
    raw = std::move(unique_raw);

    // Supplemental candidates can reveal unresolved shoulders after the first
    // merge pass, so apply the same criteria to the complete candidate set.
    merge_close_candidates();

    // Assign the deepest inter-apex trough to both material neighboring peaks.
    // A short gap is measured in acquisition intervals, not in candidate width,
    // so distant peaks cannot pull each other's integration boundary outward.
    // Sub-5% maxima remain part of the dominant peak's tail.
    const auto share_neighbor_boundaries = [&]() {
        constexpr double boundary_split_valley_fraction = 0.50;
        for (std::size_t index = 0; index + 1 < raw.size(); ++index) {
            auto &left_peak = raw[index];
            auto &right_peak = raw[index + 1];

            const auto left_edge = left_peak.cluster_right_idx;
            const auto right_edge = right_peak.cluster_left_idx;
            if (left_edge > right_edge) continue;
            const double left_height = resolution_signal[left_peak.apex_idx];
            const double right_height = resolution_signal[right_peak.apex_idx];
            const double larger_height = std::max(left_height, right_height);
            const double smaller_height = std::min(left_height, right_height);
            if (smaller_height < larger_height * material_neighbor_height_fraction) continue;

            std::size_t valley = left_edge;
            double valley_height = resolution_signal[valley];
            for (std::size_t point = left_edge; point <= right_edge && point < n; ++point) {
                if (resolution_signal[point] < valley_height) {
                    valley = point;
                    valley_height = resolution_signal[point];
                }
            }
            const bool distinct_valley = valley_height <= smaller_height * boundary_split_valley_fraction;
            const bool overlapping_windows = left_peak.end_idx >= right_peak.start_idx;
            const double interval_gap = rt[right_peak.start_idx] - rt[left_peak.end_idx];
            const double nearby_gap_limit = 6.0 * std::max(
                rt[left_peak.apex_idx + 1] - rt[left_peak.apex_idx],
                rt[right_peak.apex_idx + 1] - rt[right_peak.apex_idx]);
            const bool nearby_gap = interval_gap <= nearby_gap_limit;
            if (!distinct_valley || (!overlapping_windows && !nearby_gap)) continue;

            left_peak.end_idx = valley;
            right_peak.start_idx = valley;
        }
    };
    share_neighbor_boundaries();

    // Re-anchor candidate apices to original samples, then recalculate their
    // local walks. Reapply trough sharing afterward so those walks cannot undo
    // a shared valley between distinct neighboring peaks.
    std::vector<std::size_t> best_apices(raw.size());
    for (std::size_t index = 0; index < raw.size(); ++index) {
        best_apices[index] = raw[index].apex_idx;
        std::size_t search_start = raw[index].start_idx;
        std::size_t search_end = raw[index].end_idx;
        if (index > 0) {
            const auto midpoint = (raw[index - 1].cluster_right_idx + raw[index].cluster_left_idx) / 2;
            search_start = std::max(search_start, midpoint);
        }
        if (index + 1 < raw.size()) {
            const auto midpoint = (raw[index].cluster_right_idx + raw[index + 1].cluster_left_idx) / 2;
            search_end = std::min(search_end, midpoint);
        }
        if (index > 0) search_start = std::min(search_end, search_start + 1);
        for (std::size_t point = search_start; point <= search_end; ++point)
            if (point > 0 && point + 1 < n && intensity[point] > intensity[best_apices[index]])
                best_apices[index] = point;
    }
    for (std::size_t index = 0; index < raw.size(); ++index) {
        raw[index].apex_idx = best_apices[index];
        raw[index].apex_rt = rt[best_apices[index]];
        raw[index].height = corrected[best_apices[index]];
    }
    std::sort(raw.begin(), raw.end(), [](const RawPeak &left, const RawPeak &right) {
        return left.apex_rt < right.apex_rt;
    });
    std::vector<RawPeak> reanchored_unique;
    reanchored_unique.reserve(raw.size());
    for (const auto &candidate : raw) {
        if (!reanchored_unique.empty() &&
            (candidate.apex_idx == reanchored_unique.back().apex_idx ||
             std::abs(candidate.apex_rt - reanchored_unique.back().apex_rt) <= 1e-6)) {
            auto &kept = reanchored_unique.back();
            kept.start_idx = std::min(kept.start_idx, candidate.start_idx);
            kept.end_idx = std::max(kept.end_idx, candidate.end_idx);
            kept.height = std::max(kept.height, candidate.height);
            kept.cluster_left_idx = std::min(kept.cluster_left_idx, candidate.cluster_left_idx);
            kept.cluster_right_idx = std::max(kept.cluster_right_idx, candidate.cluster_right_idx);
            continue;
        }
        reanchored_unique.push_back(candidate);
    }
    raw = std::move(reanchored_unique);
    {
        // Re-anchoring to the raw trace may move two smoothed candidates onto
        // the same sampled peak. Repeat the apex de-duplication after that
        // refinement, using the same unsmoothed signal and valley criteria.
        std::vector<RawPeak> unique_apices;
        unique_apices.reserve(raw.size());
        for (const auto &candidate : raw) {
            if (unique_apices.empty()) {
                unique_apices.push_back(candidate);
                continue;
            }

            auto &previous = unique_apices.back();
            const double distance = candidate.apex_rt - previous.apex_rt;
            const double scan_step = std::max(
                rt[previous.apex_idx + 1] - rt[previous.apex_idx],
                rt[candidate.apex_idx + 1] - rt[candidate.apex_idx]);
            const bool within_same_sampled_apex = distance <= 3.0 * scan_step;

            double valley_height = resolution_signal[previous.apex_idx];
            for (std::size_t point = previous.apex_idx;
                 point <= candidate.apex_idx && point < n; ++point)
                valley_height = std::min(valley_height, resolution_signal[point]);
            const double smaller_apex = std::min(
                resolution_signal[previous.apex_idx], resolution_signal[candidate.apex_idx]);
            const bool no_resolving_valley = valley_height > smaller_apex * resolved_valley_fraction;

            if (within_same_sampled_apex && no_resolving_valley) {
                const auto cluster_left = std::min(previous.cluster_left_idx, candidate.cluster_left_idx);
                const auto cluster_right = std::max(previous.cluster_right_idx, candidate.cluster_right_idx);
                const auto boundary_start = std::min(previous.start_idx, candidate.start_idx);
                const auto boundary_end = std::max(previous.end_idx, candidate.end_idx);
                if (resolution_signal[candidate.apex_idx] > resolution_signal[previous.apex_idx])
                    previous = candidate;
                previous.cluster_left_idx = cluster_left;
                previous.cluster_right_idx = cluster_right;
                previous.start_idx = boundary_start;
                previous.end_idx = boundary_end;
                continue;
            }
            unique_apices.push_back(candidate);
        }
        raw = std::move(unique_apices);
    }

    // Apex re-anchoring can expose shallow tail shoulders that were not
    // adjacent in the first smoothed-candidate pass. Consolidate those here,
    // using the final raw-sample apices and the same valley-depth definition.
    // Deep valleys remain separate even when their integration windows overlap.
    if (merge && raw.size() > 1) {
        std::vector<RawPeak> consolidated;
        consolidated.reserve(raw.size());
        for (const auto &candidate : raw) {
            if (consolidated.empty()) {
                consolidated.push_back(candidate);
                continue;
            }

            auto &previous = consolidated.back();
            const auto left_apex = previous.apex_idx;
            const auto right_apex = candidate.apex_idx;
            if (left_apex >= right_apex) {
                consolidated.push_back(candidate);
                continue;
            }
            const double peak_distance = rt[right_apex] - rt[left_apex];
            double valley_height = resolution_signal[left_apex];
            for (std::size_t point = left_apex; point <= right_apex; ++point)
                valley_height = std::min(valley_height, resolution_signal[point]);
            const double smaller_apex = std::min(
                resolution_signal[left_apex], resolution_signal[right_apex]);
            const double larger_apex = std::max(
                resolution_signal[left_apex], resolution_signal[right_apex]);

            // A low tail ripple that remains inside the larger peak's already
            // assigned support is not a second reported peak. Keep this
            // cleanup independent of merge_distance: that parameter governs
            // material neighboring peaks, while this handles a small,
            // unresolved shoulder embedded in one integration window.
            const bool candidate_apex_in_previous_window =
                candidate.apex_idx <= previous.end_idx;
            const bool no_resolving_valley =
                valley_height > smaller_apex * resolved_valley_fraction;
            if (candidate_apex_in_previous_window && no_resolving_valley &&
                smaller_apex < larger_apex * material_neighbor_height_fraction) {
                previous.merged = true;
                continue;
            }

            if (peak_distance > merge_distance) {
                consolidated.push_back(candidate);
                continue;
            }
            if (valley_height <= smaller_apex * resolved_valley_fraction) {
                consolidated.push_back(candidate);
                continue;
            }

            if (smaller_apex < larger_apex * material_neighbor_height_fraction)
                continue;
            const auto cluster_left = previous.cluster_left_idx;
            const auto cluster_right = candidate.cluster_right_idx;
            const auto boundary_start = std::min(previous.start_idx, candidate.start_idx);
            const auto boundary_end = std::max(previous.end_idx, candidate.end_idx);
            if (candidate.height > previous.height) previous = candidate;
            previous.merged = true;
            previous.cluster_left_idx = cluster_left;
            previous.cluster_right_idx = cluster_right;
            previous.start_idx = boundary_start;
            previous.end_idx = boundary_end;
        }
        raw = std::move(consolidated);
    }

    for (auto &peak : raw) {
        if (peak.cluster_left_idx == peak.cluster_right_idx) {
            peak.start_idx = walk_to_base(peak.apex_idx, -1, n);
            peak.end_idx = walk_to_base(peak.apex_idx, 1, n);
        }
    }
    share_neighbor_boundaries();

    // A weak, distant response may not survive candidate filtering but can
    // still pull a merged peak's trailing walk far beyond a deep return to
    // baseline. Once a merged cluster has ended, trim at the lowest point
    // before a material, well-separated rebound when that rebound is itself
    // resolved from the merged apex. This refines integration geometry only:
    // it does not add or remove a reported apex.
    if (merge && merge_distance > 0.0) {
        constexpr double distant_rebound_distance_factor = 1.5;
        constexpr double distant_rebound_height_fraction = 0.05;
        constexpr double rebound_valley_fraction = 0.50;
        for (auto &peak : raw) {
            if (!peak.merged || peak.end_idx <= peak.apex_idx + 1) continue;

            const double apex_height = resolution_signal[peak.apex_idx];
            const double minimum_rebound_height = apex_height * distant_rebound_height_fraction;
            const double minimum_rebound_distance = merge_distance * distant_rebound_distance_factor;
            std::size_t valley_search_start = peak.apex_idx + 1;
            const double valley_search_time = rt[peak.apex_idx] + merge_distance;
            while (valley_search_start < peak.end_idx && rt[valley_search_start] < valley_search_time)
                ++valley_search_start;
            if (valley_search_start >= peak.end_idx) continue;

            for (std::size_t rebound = peak.apex_idx + 1;
                 rebound + 1 < peak.end_idx && rebound + 1 < n; ++rebound) {
                if (!(resolution_signal[rebound] > resolution_signal[rebound - 1] &&
                      resolution_signal[rebound] >= resolution_signal[rebound + 1])) continue;
                if (rt[rebound] - rt[peak.apex_idx] <= minimum_rebound_distance ||
                    resolution_signal[rebound] < minimum_rebound_height) continue;

                std::size_t trough = valley_search_start;
                double trough_height = resolution_signal[trough];
                for (std::size_t point = valley_search_start + 1;
                     point <= rebound; ++point) {
                    if (resolution_signal[point] < trough_height) {
                        trough = point;
                        trough_height = resolution_signal[point];
                    }
                }

                if (trough_height <= resolution_signal[rebound] * rebound_valley_fraction) {
                    peak.end_idx = trough;
                    break;
                }
            }
        }
    }

    // Step 8: Build final peaks with full metrics. Peak height and net area
    // use the processed intensity column. Raw height/area and baseline area
    // are reported separately from the corresponding source traces.
    std::vector<Peak> peaks;

    for (const auto &rp : raw) {
        std::size_t integration_start_idx = rp.start_idx;
        std::size_t integration_end_idx = rp.end_idx;

        const std::size_t best_idx = rp.apex_idx;
        // Shared boundaries can move past a candidate's re-anchored apex.
        // Such a candidate has no valid integration interval of its own.
        if (best_idx <= integration_start_idx || best_idx >= integration_end_idx) continue;
        const double best_intensity = intensity[best_idx];
        double pk_width = rt[integration_end_idx] - rt[integration_start_idx];
        if (!(pk_width > 0.0) || !std::isfinite(pk_width) ||
            pk_width < min_peak_width || pk_width > max_peak_width) continue;

        Peak pk;
        pk.chromatogram_index = chrom.chromatogram_index;
        pk.rt_start = rt[integration_start_idx];
        pk.rt_end = rt[integration_end_idx];
        pk.width = pk_width;
        pk.number_points = static_cast<int>(integration_end_idx - integration_start_idx + 1);

        pk.rt = rt[best_idx];
        pk.raw_height = *std::max_element(
            raw_intensity.begin() + static_cast<std::ptrdiff_t>(integration_start_idx),
            raw_intensity.begin() + static_cast<std::ptrdiff_t>(integration_end_idx + 1));
        pk.height = best_intensity;

        // Net area integrates processed intensity above a straight-line
        // baseline joining the values at the assigned boundaries.
        {
            double bl_left = intensity[integration_start_idx];
            double bl_right = intensity[integration_end_idx];
            double area = 0.0;
            for (std::size_t i = integration_start_idx + 1; i <= integration_end_idx && i < rt.size(); ++i) {
                double t = static_cast<double>(i - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double bl = bl_left + t * (bl_right - bl_left);
                const double previous_t = static_cast<double>(i - 1 - integration_start_idx) /
                    static_cast<double>(integration_end_idx - integration_start_idx);
                const double previous_bl = bl_left + previous_t * (bl_right - bl_left);
                double y = std::max(0.0, intensity[i] - bl);
                double y_prev = std::max(0.0, intensity[i - 1] - previous_bl);
                area += (rt[i] - rt[i - 1]) * (y_prev + y) * 0.5;
            }
            pk.area = area;
        }
        double raw_area = 0.0;
        double baseline_area = 0.0;
        for (std::size_t i = integration_start_idx + 1;
             i <= integration_end_idx && i < rt.size(); ++i) {
            const double dt = rt[i] - rt[i - 1];
            const double raw_left = std::max(0.0, raw_intensity[i - 1]);
            const double raw_right = std::max(0.0, raw_intensity[i]);
            raw_area += dt * (raw_left + raw_right) * 0.5;
            if (has_source_baseline) {
                const double baseline_left = std::max(0.0, chrom.baseline[i - 1]);
                const double baseline_right = std::max(0.0, chrom.baseline[i]);
                baseline_area += dt * (baseline_left + baseline_right) * 0.5;
            }
        }
        pk.raw_area = raw_area;
        pk.baseline_area = baseline_area;
        if (!(pk.area > 0.0) || !std::isfinite(pk.area) ||
            !std::isfinite(pk.raw_area) || !std::isfinite(pk.baseline_area))
            continue;

        // FWHM from processed intensity with the same linear boundary baseline.
        {
            double bl_left = intensity[integration_start_idx];
            double bl_right = intensity[integration_end_idx];
            double local_max = 0.0;
            std::size_t local_apex = best_idx;
            for (std::size_t k = integration_start_idx; k <= integration_end_idx; ++k) {
                double t = static_cast<double>(k - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double bl = bl_left + t * (bl_right - bl_left);
                double corr = std::max(0.0, intensity[k] - bl);
                if (corr > local_max) { local_max = corr; local_apex = k; }
            }
            double half = local_max * 0.5;
            double left_fwhm = rt[local_apex], right_fwhm = rt[local_apex];
            for (std::size_t k = local_apex; k > integration_start_idx; --k) {
                double t1 = static_cast<double>(k - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double t2 = static_cast<double>(k - 1 - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double c1 = std::max(0.0, intensity[k] - (bl_left + t1 * (bl_right - bl_left)));
                double c2 = std::max(0.0, intensity[k - 1] - (bl_left + t2 * (bl_right - bl_left)));
                if (c2 <= half && c1 > half) {
                    left_fwhm = rt[k - 1] + (half - c2) / (c1 - c2) * (rt[k] - rt[k - 1]); break;
                }
            }
            for (std::size_t k = local_apex; k < integration_end_idx; ++k) {
                double t1 = static_cast<double>(k - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double t2 = static_cast<double>(k + 1 - integration_start_idx) / static_cast<double>(integration_end_idx - integration_start_idx);
                double c1 = std::max(0.0, intensity[k] - (bl_left + t1 * (bl_right - bl_left)));
                double c2 = std::max(0.0, intensity[k + 1] - (bl_left + t2 * (bl_right - bl_left)));
                if (c2 <= half && c1 > half) {
                    right_fwhm = rt[k] + (half - c1) / (c2 - c1) * (rt[k + 1] - rt[k]); break;
                }
            }
            pk.fwhm = std::max(0.0, right_fwhm - left_fwhm);
        }

        // S/N uses processed apex intensity and the local processed-signal
        // noise estimate outside the detected peak boundaries.
        pk.noise = calculate_noise(intensity, integration_start_idx, integration_end_idx);
        pk.snr = pk.noise > 0.0 ? best_intensity / pk.noise : 0.0;

        // Tailing factor from processed intensity.
        pk.tailing_factor = calculate_tailing_factor(rt, intensity, best_idx, pk.rt);

        // Asymmetry at 10% of processed apex intensity.
        {
            const double ten_pct = best_intensity * 0.1;
            double t_left = pk.rt_start, t_right = pk.rt_end;
            for (std::size_t j = best_idx; j > integration_start_idx; --j)
                if (intensity[j - 1] <= ten_pct && intensity[j] > ten_pct) {
                    t_left = linear_interpolate({rt[j - 1], rt[j]}, {intensity[j - 1], intensity[j]}, ten_pct); break; }
            for (std::size_t j = best_idx; j < integration_end_idx; ++j)
                if (intensity[j + 1] <= ten_pct && intensity[j] > ten_pct) {
                    t_right = linear_interpolate({rt[j], rt[j + 1]}, {intensity[j], intensity[j + 1]}, ten_pct); break; }
            double a = pk.rt - t_left, b = t_right - pk.rt;
            pk.asymmetry = (a > 0.0 && b > 0.0) ? (b / a) : 1.0;
        }

        pk.plates = (pk.fwhm > 0.0 && pk.rt > 0.0)
            ? 5.54 * (pk.rt / pk.fwhm) * (pk.rt / pk.fwhm) : 0.0;
        pk.sharpness = (pk.width > 0.0) ? (pk.height / pk.width) : 0.0;
        pk.gaussian_r2 = calculate_gaussian_r2(rt, intensity, integration_start_idx,
                                               integration_end_idx, pk.rt, pk.height);

        // S/N filter.
        if (pk.snr <= min_snr) continue;

        pk.peak_id = static_cast<int>(peaks.size()) + 1;
        peaks.push_back(pk);
    }

    return peaks;
}



const std::vector<std::string> &header_columns()
{
    static const std::vector<std::string> columns = {"analysis", "index", "chromatogram_id", "polarity", "precursor_mz", "activation_ce", "product_mz", "signal_type", "chromatogram_type", "detector", "channel", "wavelength_nm", "units"};
    return columns;
}

const std::vector<std::string> &point_columns()
{
    static const std::vector<std::string> columns = {"analysis", "index", "chromatogram_id", "polarity", "precursor_mz", "activation_ce", "product_mz", "signal_type", "chromatogram_type", "detector", "channel", "wavelength_nm", "units", "rt", "raw_intensity", "baseline", "intensity"};
    return columns;
}

const std::vector<std::string> &peak_columns()
{
    static const std::vector<std::string> columns = {"analysis", "chromatogram_index", "peak_id", "chromatogram_id", "polarity", "precursor_mz", "product_mz", "activation_ce", "signal_type", "chromatogram_type", "detector", "channel", "wavelength_nm", "units", "rt", "rt_start", "rt_end", "height", "raw_height", "area", "raw_area", "baseline_area", "width", "fwhm", "noise", "snr", "asymmetry", "sharpness", "plates", "number_points", "eic_size", "eic_rt", "eic_intensity", "eic_raw_intensity", "eic_baseline", "integration_algorithm", "integration_status", "manual_override"};
    return columns;
}

std::string text(const nlohmann::json &row, const char *column)
{
    const auto it = row.find(column);
    if (it == row.end() || it->is_null()) return {};
    return it->is_string() ? it->get<std::string>() : it->dump();
}

double real(const nlohmann::json &row, const char *column)
{
    const auto it = row.find(column);
    if (it == row.end() || it->is_null()) return 0.0;
    return it->is_number() ? it->get<double>() : std::stod(it->get<std::string>());
}

int integer(const nlohmann::json &row, const char *column)
{
    const auto it = row.find(column);
    if (it == row.end() || it->is_null()) return 0;
    return it->is_number() ? it->get<int>() : std::stoi(it->get<std::string>());
}

bool boolean(const nlohmann::json &row, const char *column)
{
    const auto it = row.find(column);
    if (it == row.end() || it->is_null()) return false;
    if (it->is_boolean()) return it->get<bool>();
    return text(row, column) == "true" || text(row, column) == "1";
}

HeaderMap make_header_map(const nlohmann::json &rows)
{
    HeaderMap result;
    for (const auto &row : rows)
    {
        HeaderInfo info;
        info.chromatogram_id = text(row, "chromatogram_id");
        info.polarity = integer(row, "polarity");
        info.precursor_mz = normalize_mz(real(row, "precursor_mz"));
        info.activation_ce = real(row, "activation_ce");
        info.product_mz = normalize_mz(real(row, "product_mz"));
        info.signal_type = text(row, "signal_type");
        info.chromatogram_type = text(row, "chromatogram_type");
        info.detector = text(row, "detector");
        info.channel = text(row, "channel");
        info.wavelength_nm = real(row, "wavelength_nm");
        info.units = text(row, "units");
        result[{text(row, "analysis"), integer(row, "index")}] = std::move(info);
    }
    return result;
}

void append_header_fields(nlohmann::json &row, const HeaderInfo &header)
{
    row["chromatogram_id"] = header.chromatogram_id;
    row["polarity"] = header.polarity;
    row["precursor_mz"] = normalize_mz(header.precursor_mz);
    row["activation_ce"] = header.activation_ce;
    row["product_mz"] = normalize_mz(header.product_mz);
    row["signal_type"] = header.signal_type;
    row["chromatogram_type"] = header.chromatogram_type;
    row["detector"] = header.detector;
    row["channel"] = header.channel;
    row["wavelength_nm"] = header.wavelength_nm;
    row["units"] = header.units;
}

bool selected_analysis(const nlohmann::json &parameters, const nlohmann::json &row)
{
    const auto wanted = parameters.value("analysis_names", nlohmann::json::array());
    if (wanted.empty()) return true;
    const auto name = text(row, "analysis");
    for (const auto &value : wanted)
        if (value.get<std::string>() == name) return true;
    return false;
}

bool selected_index(const nlohmann::json &parameters, int index)
{
    const auto wanted = parameters.value("indices", nlohmann::json::array());
    if (wanted.empty()) return true;
    for (const auto &value : wanted)
        if (value.get<int>() == index) return true;
    return false;
}

}
