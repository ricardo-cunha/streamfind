#include "numeric_operations.hpp"
#include "streamfind/numeric_series.hpp"
#include "streamfind/operation_execution_context.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace streamfind::core_operations::detail {

namespace numeric_adapter {
const Json &input(const Json &inputs, const char *name) {
    const auto &value = inputs.at(name);
    return value.is_object() && value.contains("result_id") && value.contains("payload")
        ? value.at("payload") : value;
}

numeric::Vector vector(const Json &value, bool allow_null = false) {
    if (!value.is_array()) throw std::invalid_argument("Expected a numeric array");
    numeric::Vector result;
    result.reserve(value.size());
    for (const auto &v : value) {
        if (allow_null && v.is_null()) result.push_back(std::numeric_limits<double>::quiet_NaN());
        else if (v.is_number() && std::isfinite(v.get<double>())) result.push_back(v.get<double>());
        else throw std::invalid_argument("Numeric array contains a nonfinite or nonnumeric value");
    }
    return result;
}

Json peak_json(const numeric::Peak &p) {
    return {{"index", p.index}, {"sign", p.sign}, {"x", p.x}, {"height", p.height},
            {"prominence", p.prominence}, {"left", p.left}, {"right", p.right}, {"area", p.area}};
}
numeric::Peak peak_value(const Json &p) {
    return {p.at("index").get<std::size_t>(), p.at("sign").get<int>(), p.at("x").get<double>(),
            p.at("height").get<double>(), p.at("prominence").get<double>(),
            p.at("left").get<double>(), p.at("right").get<double>(), p.at("area").get<double>()};
}
numeric::Matrix matrix(const Json &value) {
    if (!value.is_array()) throw std::invalid_argument("Expected a numeric matrix");
    numeric::Matrix rows;
    for (const auto &row : value) rows.push_back(vector(row));
    return numeric::stack_rows(rows);
}
} // namespace numeric_adapter

Json prepare_numeric_pair(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    const auto result = numeric::prepare_pair(numeric_adapter::vector(numeric_adapter::input(in, "x"), true),
        numeric_adapter::vector(numeric_adapter::input(in, "y"), true),
        p.at("minimum_length").get<std::size_t>(), p.at("duplicate_policy").get<std::string>());
    std::vector<std::int64_t> indices(result.source_indices.begin(), result.source_indices.end());
    return {{"x", result.x}, {"y", result.y}, {"source_indices", indices},
            {"dropped", result.dropped}};
}

Json numeric_common_grid(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    numeric::Matrix coordinates;
    for (const auto &v : numeric_adapter::input(in, "coordinates"))
        coordinates.push_back(numeric_adapter::vector(v.is_object() && v.contains("payload") ? v.at("payload") : v));
    return {{"grid", numeric::common_grid(coordinates)}};
}

Json interpolate_numeric(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    return {{"values", numeric::interpolate(numeric_adapter::vector(numeric_adapter::input(in, "x")),
        numeric_adapter::vector(numeric_adapter::input(in, "y")),
        numeric_adapter::vector(numeric_adapter::input(in, "grid")))}};
}

Json stack_numeric_rows(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    numeric::Matrix rows;
    for (const auto &v : numeric_adapter::input(in, "rows"))
        rows.push_back(numeric_adapter::vector(v.is_object() && v.contains("payload") ? v.at("payload") : v));
    return {{"matrix", numeric::stack_rows(rows)}};
}

Json numeric_matrix_shape(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto matrix = numeric_adapter::matrix(numeric_adapter::input(in, "matrix"));
    return {{"row_count", matrix.size()}, {"column_count", matrix.front().size()}};
}

Json subtract_numeric_reference(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto m = numeric_adapter::matrix(numeric_adapter::input(in, "matrix"));
    const auto r = numeric_adapter::vector(numeric_adapter::input(in, "reference"));
    return {{"matrix", numeric::subtract_reference(m, r)}};
}

Json summarize_numeric_rows(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto m = numeric_adapter::matrix(numeric_adapter::input(in, "matrix"));
    const auto summary = numeric::summarize_rows(m);
    Json sd = Json::array();
    for (const auto &v : summary.sd) { if (v) sd.push_back(*v); else sd.push_back(nullptr); }
    return {{"mean", summary.mean}, {"sd", sd}};
}

Json estimate_numeric_baseline(OperationExecutionContext &c, const Json &p, const std::string &, const Json &in) {
    const auto iterations = p.at("iterations").get<std::size_t>();
    if (iterations == 0 || iterations > 1000) throw std::invalid_argument("Baseline iterations must be between 1 and 1000");
    const auto result = numeric::robust_baseline(numeric_adapter::vector(numeric_adapter::input(in, "signal")),
        p.at("lambda").get<double>(), iterations, p.at("cutoff").get<double>(),
        [&] { return c.cancellation_requested(); });
    return {{"baseline", result.values}, {"diagnostics", {{"iterations", result.iterations},
        {"scale", result.scale}, {"stop_reason", result.stop_reason}}}};
}

Json detect_numeric_peaks(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    const auto peaks = numeric::detect_peaks(numeric_adapter::vector(numeric_adapter::input(in, "x")),
        numeric_adapter::vector(numeric_adapter::input(in, "signal")), p.at("prominence_factor").get<double>(),
        p.at("distance").get<std::size_t>(), p.at("relative_height").get<double>());
    Json result = Json::array();
    for (const auto &peak : peaks) result.push_back(numeric_adapter::peak_json(peak));
    return {{"peaks", result}};
}

Json match_numeric_peak(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    std::vector<numeric::Peak> peaks;
    for (const auto &v : numeric_adapter::input(in, "peaks")) peaks.push_back(numeric_adapter::peak_value(v));
    const auto peak = numeric::match_peak(peaks, p.at("target").get<double>(), p.at("tolerance").get<double>());
    return {{"match", peak ? numeric_adapter::peak_json(*peak) : Json(nullptr)}, {"found", peak.has_value()}};
}

Json integrate_numeric_interval(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    return {{"area", numeric::integrate_interval(numeric_adapter::vector(numeric_adapter::input(in, "x")),
        numeric_adapter::vector(numeric_adapter::input(in, "y")), p.at("left").get<double>(),
        p.at("right").get<double>())}};
}

Json summarize_numeric_measurements(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto &values = numeric_adapter::input(in, "measurements");
    if (!values.is_array()) throw std::invalid_argument("Expected nullable real measurements");
    std::vector<std::optional<double>> measurements;
    for (const auto &value : values) {
        if (value.is_null()) measurements.push_back(std::nullopt);
        else if (value.is_number()) measurements.push_back(value.get<double>());
        else throw std::invalid_argument("Expected real measurements or null");
    }
    const auto summary = numeric::summarize_measurements(measurements);
    if (!summary) return {{"summary", {{"count", 0}, {"mean", nullptr}, {"sd", nullptr}, {"rsd", nullptr}}}};
    return {{"summary", {{"count", summary->count}, {"mean", summary->mean},
        {"sd", summary->sd ? Json(*summary->sd) : Json(nullptr)},
        {"rsd", summary->rsd ? Json(*summary->rsd) : Json(nullptr)}}}};
}

Json paired_extremum(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    const auto [x, y] = numeric::paired_extremum(
        numeric_adapter::vector(numeric_adapter::input(in, "x")),
        numeric_adapter::vector(numeric_adapter::input(in, "y")), p.at("mode") == "minimum");
    return {{"coordinate", x}, {"value", y}};
}

Json highest_numeric_peak(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto &peaks = numeric_adapter::input(in, "peaks");
    const Json *best = nullptr;
    for (const auto &peak : peaks) {
        if (peak.at("sign") == 1 && (!best || peak.at("height").get<double>() > best->at("height").get<double>()))
            best = &peak;
    }
    if (!best) throw std::invalid_argument("No positive peak was detected");
    return {{"coordinate", best->at("x")}, {"height", best->at("height")},
        {"prominence", best->at("prominence")}, {"left", best->at("left")},
        {"right", best->at("right")}, {"area", best->at("area")}};
}

Json numeric_arithmetic(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    const auto number = [&](const char *name) {
        const auto &value = numeric_adapter::input(in, name);
        if (!value.is_number() || !std::isfinite(value.get<double>()))
            throw std::invalid_argument("Arithmetic requires finite real values");
        return value.get<double>();
    };
    const auto left = number("left"), right = number("right");
    const auto mode = p.at("mode").get<std::string>();
    double value;
    if (mode == "add") value = left + right;
    else if (mode == "subtract") value = left - right;
    else if (mode == "multiply") value = left * right;
    else if (mode == "divide") {
        if (right == 0) throw std::invalid_argument("Division by zero");
        value = left / right;
    } else throw std::invalid_argument("Unknown arithmetic mode");
    if (!std::isfinite(value)) throw std::invalid_argument("Arithmetic result is not finite");
    return value;
}

Json numeric_array_at(OperationExecutionContext &, const Json &p, const std::string &, const Json &in) {
    const auto values = numeric_adapter::vector(numeric_adapter::input(in, "values"));
    const auto index = p.at("index").get<std::size_t>();
    if (index >= values.size()) throw std::invalid_argument("Array index out of range");
    return values[index];
}

Json numeric_array_from_values(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto &values = numeric_adapter::input(in, "scalars");
    Json result = Json::array();
    for (const auto &value : values) {
        const auto &scalar = value.is_object() && value.contains("payload") ? value.at("payload") : value;
        if (!scalar.is_number() || !std::isfinite(scalar.get<double>()))
            throw std::invalid_argument("Expected finite real values");
        result.push_back(scalar);
    }
    return {{"values", result}};
}

Json inverse_linear_fit(OperationExecutionContext &, const Json &, const std::string &, const Json &in) {
    const auto fit = numeric::fit_inverse_linear(numeric_adapter::vector(numeric_adapter::input(in, "x")),
                                                numeric_adapter::vector(numeric_adapter::input(in, "y")));
    return {{"coefficients", fit.coefficients}, {"fitted", fit.fitted}, {"residuals", fit.residuals}};
}

Json lookup_real_string(OperationExecutionContext &, const Json &p, const std::string &, const Json &) {
    const auto &key = p.at("key");
    const auto &keys = p.at("keys"), &values = p.at("values");
    if (!key.is_number() || !keys.is_array() || !values.is_array() || keys.size() != values.size())
        throw std::invalid_argument("Lookup requires matching keys and values");
    std::optional<std::string> found;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (!keys[i].is_number() || !values[i].is_string())
            throw std::invalid_argument("Lookup keys must be real and values must be strings");
        if (keys[i].get<double>() == key.get<double>()) {
            if (found) throw std::invalid_argument("Duplicate lookup key");
            found = values[i].get<std::string>();
        }
    }
    if (!found) throw std::invalid_argument("No value for the requested lookup key");
    return *found;
}

} // namespace streamfind::core_operations::detail
