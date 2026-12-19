#include "streamfind/numeric_series.hpp"
#include <nlohmann/json.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace streamfind::numeric::test {
using Json = nlohmann::json;
Json nullable_values(const std::vector<std::optional<double>> &values) {
    Json result = Json::array();
    for (const auto &v : values) { if (v) result.push_back(*v); else result.push_back(nullptr); }
    return result;
}
Json reference_run(const Json &input) {
    Matrix xs, ys;
    Json prepared = Json::array();
    for (const auto &pair : input.at("pairs")) {
        const auto p = prepare_pair(pair.at("x").get<Vector>(), pair.at("y").get<Vector>(), 10, "first");
        xs.push_back(p.x);
        ys.push_back(p.y);
        prepared.push_back({{"x", p.x}, {"y", p.y}});
    }
    if (xs.size() == 1) {
        const auto baseline = robust_baseline(ys[0], 1e6, 30, 2.5);
        const auto corrected = subtract_reference({ys[0]}, baseline.values).front();
        const auto peak = match_peak(detect_peaks(xs[0], corrected, 5, 3, 0.5), 1.712, 0.05);
        Json match = nullptr;
        if (peak) match = {{"x", peak->x}, {"height", peak->height}, {"prominence", peak->prominence},
                           {"left", peak->left}, {"right", peak->right}, {"area", peak->area}, {"sign", peak->sign}};
        return {{"prepared", prepared}, {"baseline", baseline.values}, {"final", corrected}, {"peak", match}};
    }
    if (xs.size() != 6) throw std::invalid_argument("Reference comparison requires one or six traces");
    const auto grid = common_grid(xs);
    Matrix aligned;
    for (std::size_t i = 0; i < xs.size(); ++i) aligned.push_back(interpolate(xs[i], ys[i], grid));
    const Matrix sample(aligned.begin(), aligned.begin()+3), blank(aligned.begin()+3, aligned.end());
    const auto sm = summarize_rows(sample), bm = summarize_rows(blank);
    const auto corrected = subtract_reference(sample, bm.mean);
    const auto cm = summarize_rows(corrected);
    const auto baseline = robust_baseline(cm.mean, 1e6, 30, 2.5);
    const auto final = subtract_reference(corrected, baseline.values);
    const auto fm = summarize_rows(final);
    const auto peaks = detect_peaks(grid, fm.mean, 5, 3, 0.5);
    const auto peak = match_peak(peaks, 1.712, 0.05);
    Json match = nullptr;
    if (peak) match = {{"x", peak->x}, {"height", peak->height}, {"prominence", peak->prominence},
                       {"left", peak->left}, {"right", peak->right}, {"area", peak->area}, {"sign", peak->sign}};
    return {{"prepared", prepared}, {"grid", grid}, {"aligned", aligned}, {"sample_mean", sm.mean},
            {"sample_sd", nullable_values(sm.sd)}, {"blank_mean", bm.mean}, {"blank_sd", nullable_values(bm.sd)},
            {"corrected", corrected}, {"corrected_mean", cm.mean}, {"corrected_sd", nullable_values(cm.sd)},
            {"baseline", baseline.values}, {"final", final}, {"final_mean", fm.mean}, {"final_sd", nullable_values(fm.sd)},
            {"peak", match}, {"iterations", baseline.iterations}, {"scale", baseline.scale}};
}
}

namespace streamfind::numeric::test {
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}
void near(double actual, double expected, double tolerance = 1e-8) {
    require(std::abs(actual - expected) <= tolerance, "Unexpected numeric value");
}
template<class F> void rejects(F action) {
    try { action(); } catch (const std::invalid_argument &) { return; }
    throw std::runtime_error("Expected invalid input to be rejected");
}
void run() {
    const auto pair = prepare_pair({2, 1, 1, 3, 4}, {20, 10, 11, 30, NAN}, 3, "first");
    require(pair.x == Vector({1, 2, 3}) && pair.y == Vector({10, 20, 30}) &&
            pair.source_indices == std::vector<std::size_t>({1, 0, 3}) && pair.dropped == 2, "Pair mapping");
    rejects([] { prepare_pair({1, 1}, {2, 3}, 2, "fail"); });
    const auto grid = common_grid({{0, 1, 2, 3}, {1, 2, 4}});
    require(grid == Vector({1, 2, 3}), "Common grid");
    require(interpolate({0, 2, 4}, {0, 4, 8}, grid) == Vector({2, 4, 6}), "Interpolation");
    rejects([] { interpolate({0, 1}, {0, 1}, {2}); });
    const auto rows = subtract_reference({{2, 4}, {4, 8}}, {1, 2});
    require(rows == Matrix({{1, 2}, {3, 6}}), "Broadcast subtraction");
    const auto summary = summarize_rows(rows);
    near(summary.mean[0], 2);
    near(*summary.sd[0], std::sqrt(2.0));
    require(!summarize_rows({{1, 2}}).sd[0], "Single replicate SD must be absent");
    const auto measurements = summarize_measurements({1.0, std::nullopt, 3.0});
    require(measurements && measurements->count == 2, "Measurement count");
    near(measurements->mean, 2);
    near(*measurements->sd, std::sqrt(2.0));
    near(*measurements->rsd, 50 * std::sqrt(2.0));
    require(!summarize_measurements({std::nullopt}), "Missing measurements");
    rejects([] { stack_rows({{1}, {1, 2}}); });
    const auto baseline = robust_baseline({2, 4, 6, 8, 10, 12}, 1e6, 30, 2.5);
    for (std::size_t i = 0; i < baseline.values.size(); ++i)
        near(baseline.values[i], 2 + 2 * static_cast<double>(i), 1e-6);
    require(baseline.iterations >= 1 && baseline.iterations <= 30, "Baseline diagnostics");
    const Vector x{0, 1, 2, 3, 4, 5, 6}, y{0, 1, 3, 1, 0, -2, 0};
    const auto peaks = detect_peaks(x, y, 0, 1, 0.5);
    const auto peak = match_peak(peaks, 2.1, 0.2);
    require(peak && peak->sign == 1 && peak->index == 2, "Positive peak");
    near(peak->left, 1.25);
    near(peak->right, 2.75);
    require(match_peak(peaks, 5, 0)->sign == -1, "Negative peak");
    require(!match_peak(peaks, 20, 1), "Absent peak");
    near(integrate_interval({0, 1, 2}, {0, -2, 0}, 0.5, 1.5), -1.5);
    const auto minimum = paired_extremum({1, 2, 3}, {4, -2, -2}, true);
    near(minimum.first, 2);
    near(minimum.second, -2);
    rejects([] { paired_extremum({1}, {}, true); });
    const Vector fit_x{1, 2, 3, 5, 8}, fit_y{9, 9.5, 11, 14.6, 20.375};
    const auto fit = fit_inverse_linear(fit_x, fit_y);
    near(fit.coefficients[0], 4);
    near(fit.coefficients[1], 3);
    near(fit.coefficients[2], 2);
    for (auto residual : fit.residuals) near(residual, 0);
    rejects([] { fit_inverse_linear({1, 1, 2}, {1, 2, 3}); });
    rejects([] { fit_inverse_linear({0, 1, 2}, {1, 2, 3}); });
}
}

int main(int argc, char **) {
    try {
        if (argc > 1) {
            nlohmann::json input;
            std::cin >> input;
            std::cout << streamfind::numeric::test::reference_run(input).dump();
        } else streamfind::numeric::test::run();
        return 0;
    }
    catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
