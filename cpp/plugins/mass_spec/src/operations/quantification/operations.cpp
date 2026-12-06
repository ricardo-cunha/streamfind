#include "operations/quantification/operations.hpp"

#include "operations/base.hpp"
#include "streamfind/sdk/debug_session.hpp"
#include "streamfind/sdk/table_batch_builder.hpp"
#include "utils/calibration.hpp"
#include "utils/chromatograms.hpp"
#include "utils/quantification.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <stdexcept>
#include <cmath>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <limits>
#include <numeric>
#include <random>
#include <filesystem>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <arrow/array.h>
#include <arrow/io/file.h>
#include <arrow/ipc/api.h>

namespace streamfind::mass_spec::quantification
{
namespace detail
{
const std::vector<std::string> quantification_method_columns{
    "target_id", "role", "internal_standard_id", "rt", "rt_tolerance", "response_metric",
    "normalization", "regression_model", "weighting", "intercept_mode", "replicate_mode",
    "quantifier_polarity", "quantifier_precursor_mz", "quantifier_product_mz",
    "quantifier_mz_tolerance_ppm", "qualifier_polarity", "qualifier_precursor_mz",
    "qualifier_product_mz", "qualifier_mz_tolerance_ppm", "expected_ratio", "ratio_tolerance", "enabled"};
const std::vector<std::string> quantification_method_types{
    "string", "string", "string", "real", "real", "string", "string", "string", "string", "string",
    "string", "integer", "real", "real", "real", "integer", "real", "real", "real", "real", "real", "boolean"};

using Json = nlohmann::json;

void reject(const std::vector<utils::ValidationError> &errors)
{
    if (!errors.empty())
        throw std::invalid_argument(utils::format_validation_errors(errors));
}

std::vector<sdk::TableBatchBuilder::Column> table_schema(
    const std::vector<std::string> &columns, const std::vector<std::string> &types)
{
    std::vector<sdk::TableBatchBuilder::Column> schema;
    schema.reserve(columns.size());
    for (std::size_t index = 0; index < columns.size(); ++index) {
        const auto &type = types.at(index);
        if (type == "integer") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_INT64});
        else if (type == "real") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_FLOAT64});
        else if (type == "boolean") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_BOOL});
        else if (type == "timestamp") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_TIMESTAMP});
        else if (type == "decimal") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_DECIMAL});
        else if (type == "array") schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_UTF8, true,
                                                     STREAMFIND_PLUGIN_COLUMN_FLOAT64});
        else schema.push_back({columns[index], STREAMFIND_PLUGIN_COLUMN_UTF8});
    }
    return schema;
}

using TypedRow = std::vector<sdk::TableBatchBuilder::Cell>;

void emit_typed_rows(sdk::PluginProjectAccess &access, const std::string &contract,
                     const std::vector<std::string> &columns,
                     const std::vector<std::string> &types,
                     const std::vector<TypedRow> &rows)
{
    sdk::TableBatchBuilder output(table_schema(columns, types));
    for (const auto &row : rows) output.append_row(row);
    output.emit(access, contract);
}

std::size_t column_index(const std::vector<std::string> &columns, const std::string &name)
{
    const auto found = std::find(columns.begin(), columns.end(), name);
    if (found == columns.end()) throw std::logic_error("unknown quantification result column: " + name);
    return static_cast<std::size_t>(std::distance(columns.begin(), found));
}

void set_cell(TypedRow &row, const std::vector<std::string> &columns,
              const std::string &name, sdk::TableBatchBuilder::Cell value)
{
    row.at(column_index(columns, name)) = std::move(value);
}

const sdk::TableBatchBuilder::Cell &get_cell(const TypedRow &row,
                                              const std::vector<std::string> &columns,
                                              const std::string &name)
{
    return row.at(column_index(columns, name));
}

std::string row_text(const TypedRow &row, const std::vector<std::string> &columns,
                     const std::string &name)
{
    const auto &cell = get_cell(row, columns, name);
    if (const auto value = std::get_if<std::string>(&cell)) return *value;
    return {};
}

double row_number(const TypedRow &row, const std::vector<std::string> &columns,
                  const std::string &name, const double fallback = std::numeric_limits<double>::quiet_NaN())
{
    const auto &cell = get_cell(row, columns, name);
    if (const auto value = std::get_if<double>(&cell)) return *value;
    if (const auto value = std::get_if<std::int64_t>(&cell)) return static_cast<double>(*value);
    return fallback;
}

bool row_boolean(const TypedRow &row, const std::vector<std::string> &columns,
                 const std::string &name, const bool fallback = false)
{
    const auto &cell = get_cell(row, columns, name);
    if (const auto value = std::get_if<bool>(&cell)) return *value;
    return fallback;
}

sdk::TableBatchBuilder::Cell config_cell(const Json &source, const std::string &field,
                                        const std::string &type, const Json *default_value)
{
    const auto it = source.find(field);
    const Json *value = it == source.end() || it->is_null() ? default_value : &*it;
    if (value == nullptr || value->is_null()) return std::monostate{};
    if (type == "integer") return value->get<std::int64_t>();
    if (type == "real") return value->get<double>();
    if (type == "boolean") return value->get<bool>();
    if (value->is_string()) return value->get<std::string>();
    return value->dump();
}

void append_config_row(sdk::TableBatchBuilder &output, const Json &source,
                       const std::vector<std::string> &columns,
                       const std::vector<std::string> &types,
                       const std::map<std::string, Json> &defaults = {})
{
    std::vector<sdk::TableBatchBuilder::Cell> row;
    row.reserve(columns.size());
    for (std::size_t index = 0; index < columns.size(); ++index) {
        const auto fallback = defaults.find(columns[index]);
        row.push_back(config_cell(source, columns[index], types[index],
                                  fallback == defaults.end() ? nullptr : &fallback->second));
    }
    output.append_row(row);
}

void emit_mrm_method_rows(sdk::PluginProjectAccess &access, const Json &method)
{
    sdk::TableBatchBuilder rows(table_schema(quantification_method_columns, quantification_method_types));
    for (const auto &target : method)
        append_config_row(rows, target, quantification_method_columns, quantification_method_types);
    rows.emit(access, "mrm_quantification_method_result");
}

bool has_value(const Json &row, const std::string &field)
{
    const auto it = row.find(field);
    if (it == row.end() || it->is_null()) return false;
    if (it->is_string()) return !it->get<std::string>().empty();
    return true;
}

std::string text_value(const Json &row, const std::string &field)
{
    const auto it = row.find(field);
    if (it == row.end() || it->is_null()) return {};
    return it->is_string() ? it->get<std::string>() : it->dump();
}

bool is_water_blank(const Json &row)
{
    if (text_value(row, "sample_type") != "blank") return false;
    auto analysis = text_value(row, "analysis");
    std::transform(analysis.begin(), analysis.end(), analysis.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return analysis.find("wasser") != std::string::npos;
}

struct PeakRecord
{
    std::string analysis;
    std::string chromatogram_id;
    std::string signal_type;
    std::string chromatogram_type;
    std::string detector;
    std::optional<std::int64_t> chromatogram_index;
    std::optional<std::int64_t> peak_id;
    std::optional<std::int64_t> polarity;
    std::optional<std::int64_t> eic_size;
    std::optional<double> rt;
    std::optional<double> rt_start;
    std::optional<double> rt_end;
    std::optional<double> height;
    std::optional<double> area;
    std::optional<double> precursor_mz;
    std::optional<double> product_mz;
    std::optional<double> wavelength_nm;
    bool has_eic_rt = false;
    bool has_eic_intensity = false;
    std::vector<double> eic_rt;
    std::vector<double> eic_intensity;
};

bool has_value(const PeakRecord &row, const std::string &field)
{
    if (field == "signal_type") return !row.signal_type.empty();
    if (field == "chromatogram_type") return !row.chromatogram_type.empty();
    if (field == "detector") return !row.detector.empty();
    if (field == "polarity") return row.polarity.has_value();
    if (field == "precursor_mz") return row.precursor_mz.has_value();
    if (field == "product_mz") return row.product_mz.has_value();
    if (field == "wavelength_nm") return row.wavelength_nm.has_value();
    return false;
}

std::string text_value(const PeakRecord &row, const std::string &field)
{
    if (field == "signal_type") return row.signal_type;
    if (field == "chromatogram_type") return row.chromatogram_type;
    if (field == "detector") return row.detector;
    return {};
}

double number_value(const PeakRecord &row, const std::string &field, double fallback = 0.0)
{
    if (field == "rt") return row.rt.value_or(fallback);
    if (field == "height") return row.height.value_or(fallback);
    if (field == "area") return row.area.value_or(fallback);
    if (field == "precursor_mz") return row.precursor_mz.value_or(fallback);
    if (field == "product_mz") return row.product_mz.value_or(fallback);
    if (field == "wavelength_nm") return row.wavelength_nm.value_or(fallback);
    return fallback;
}

int integer_value(const PeakRecord &row, const std::string &field, int fallback = 0)
{
    if (field == "chromatogram_index") return row.chromatogram_index.value_or(fallback);
    if (field == "peak_id") return row.peak_id.value_or(fallback);
    if (field == "polarity") return row.polarity.value_or(fallback);
    return fallback;
}

double number_value(const Json &row, const std::string &field, double fallback = 0.0)
{
    const auto it = row.find(field);
    return it == row.end() || it->is_null() ? fallback : it->get<double>();
}

int integer_value(const Json &row, const std::string &field, int fallback = 0)
{
    const auto it = row.find(field);
    return it == row.end() || it->is_null() ? fallback : it->get<int>();
}

bool real_matches_if_present(const Json &method, const PeakRecord &header,
                            const std::string &method_field, const std::string &header_field,
                            double tolerance)
{
    if (!has_value(method, method_field)) return true;
    if (!has_value(header, header_field)) return false;
    return std::abs(number_value(method, method_field) - number_value(header, header_field)) <= tolerance;
}

bool transition_matches(const Json &method, const PeakRecord &header, const std::string &prefix)
{
    const auto polarity_field = prefix + "_polarity";
    // Some vendor chromatogram headers expose polarity as 0 (unknown) even
    // though the transition itself is fully identified by its precursor and
    // product m/z. Unknown polarity must not prevent a valid MRM match.
    if (has_value(method, polarity_field) && integer_value(header, "polarity") != 0 &&
        integer_value(method, polarity_field) != integer_value(header, "polarity")) return false;

    const auto mz_tolerance = has_value(method, prefix + "_mz_tolerance_ppm")
        ? number_value(method, prefix + "_mz_tolerance_ppm") : 20.0;
    const auto precursor = has_value(method, prefix + "_precursor_mz")
        ? number_value(method, prefix + "_precursor_mz") : 0.0;
    const auto product = has_value(method, prefix + "_product_mz")
        ? number_value(method, prefix + "_product_mz") : 0.0;
    if (precursor > 0.0 && !real_matches_if_present(method, header, prefix + "_precursor_mz", "precursor_mz",
                                                       precursor * mz_tolerance * 1e-6)) return false;
    if (product > 0.0 && !real_matches_if_present(method, header, prefix + "_product_mz", "product_mz",
                                                    product * mz_tolerance * 1e-6)) return false;
    return true;
}

struct PeakSelection
{
    std::string status = "channel_mismatch";
    PeakRecord peak;
    int candidates = 0;
    std::vector<int> candidate_peak_ids;
};

std::string candidate_peak_ids_text(const PeakSelection &selection)
{
    std::ostringstream ids;
    for (std::size_t index = 0; index < selection.candidate_peak_ids.size(); ++index)
    {
        if (index != 0) ids << ',';
        ids << selection.candidate_peak_ids[index];
    }
    return ids.str();
}

PeakSelection select_peak(const Json &method, const std::string &prefix, const std::string &analysis,
                          const std::map<std::pair<std::string, int>, std::vector<PeakRecord>> &peaks_by_chromatogram)
{
    std::vector<PeakRecord> candidates;
    bool channel_matches = false;
    const auto has_rt = has_value(method, "rt");
    const auto expected_rt = has_rt ? number_value(method, "rt") : 0.0;
    const auto rt_tolerance = has_value(method, "rt_tolerance")
        ? number_value(method, "rt_tolerance") : 30.0;
    std::set<int> eligible_channels;
    for (auto it = peaks_by_chromatogram.lower_bound({analysis, std::numeric_limits<int>::min()});
         it != peaks_by_chromatogram.end() && it->first.first == analysis; ++it)
    {
        for (const auto &peak : it->second)
        {
            if (!transition_matches(method, peak, prefix)) continue;
            channel_matches = true;
            if (has_rt && std::abs(number_value(peak, "rt") - expected_rt) > rt_tolerance) continue;
            candidates.push_back(peak);
            if (method.value("mrm_only", false)) eligible_channels.insert(it->first.second);
        }
    }
    if (candidates.empty())
    {
        PeakSelection result;
        result.status = channel_matches ? "peak_not_found" : "channel_mismatch";
        return result;
    }
    if (eligible_channels.size() > 1)
    {
        PeakSelection result;
        result.status = "ambiguous_channel";
        result.candidates = static_cast<int>(candidates.size());
        for (const auto &candidate : candidates)
            if (candidate.peak_id) result.candidate_peak_ids.push_back(*candidate.peak_id);
        return result;
    }
    // The retention-time window limits eligibility; it must not make a
    // multi-peak result ambiguous. Once candidates are inside the window,
    // choose the most intense apex. Area is retained as the quantification
    // response, but peak selection must prefer the highest intensity when a
    // trace contains multiple eligible peaks in the window.
    std::sort(candidates.begin(), candidates.end(), [&](const PeakRecord &left, const PeakRecord &right) {
        if (number_value(left, "height") != number_value(right, "height"))
            return number_value(left, "height") > number_value(right, "height");
        if (number_value(left, "area") != number_value(right, "area"))
            return number_value(left, "area") > number_value(right, "area");
        if (number_value(left, "height") != number_value(right, "height"))
            return number_value(left, "height") > number_value(right, "height");
        if (has_rt)
        {
            const auto left_distance = std::abs(number_value(left, "rt") - expected_rt);
            const auto right_distance = std::abs(number_value(right, "rt") - expected_rt);
            if (left_distance != right_distance) return left_distance < right_distance;
        }
        if (integer_value(left, "chromatogram_index") != integer_value(right, "chromatogram_index"))
            return integer_value(left, "chromatogram_index") < integer_value(right, "chromatogram_index");
        return integer_value(left, "peak_id") < integer_value(right, "peak_id");
    });
    PeakSelection result;
    result.status = "matched";
    result.peak = candidates.front();
    result.candidates = static_cast<int>(candidates.size());
    result.candidate_peak_ids.reserve(candidates.size());
    for (const auto &candidate : candidates)
        if (candidate.peak_id) result.candidate_peak_ids.push_back(*candidate.peak_id);
    return result;
}

double response_value(const PeakRecord &peak, const Json &method)
{
    const auto metric = text_value(method, "response_metric");
    return metric == "height" ? peak.height.value_or(0.0) : peak.area.value_or(0.0);
}

const std::vector<std::string> quantification_columns{
    "analysis", "target_id", "role", "sample_type", "calibration_level", "nominal_concentration",
    "dilution_factor", "exclude", "internal_standard_id", "normalization", "chromatogram_index", "peak_id", "peak_rt",
    "peak_rt_start", "peak_rt_end", "peak_area", "peak_height", "eic_size", "eic_rt", "eic_intensity", "qualifier_eic_size", "qualifier_eic_rt",
    "qualifier_eic_intensity", "internal_standard_eic_size", "internal_standard_eic_rt", "internal_standard_eic_intensity",
    "quantifier_chromatogram_id", "qualifier_chromatogram_id", "qualifier_chromatogram_index", "qualifier_peak_id",
    "qualifier_peak_rt", "qualifier_peak_rt_start", "qualifier_peak_rt_end", "qualifier_peak_area", "qualifier_peak_height",
    "internal_standard_peak_rt", "internal_standard_peak_rt_start", "internal_standard_peak_rt_end", "internal_standard_peak_area", "internal_standard_peak_height",
    "qualifier_rt_error", "qualifier_candidate_count", "candidate_peak_ids", "qualifier_candidate_peak_ids",
    "response_metric", "response", "internal_standard_response", "internal_standard_concentration", "response_ratio", "qualifier_response", "qualifier_ratio",
    "status", "quantifier_status", "internal_standard_status", "candidate_count", "qualifier_status", "included",
    "back_calculated_concentration", "regression_concentration", "residual", "relative_residual", "exclusion_reason", "rt_error", "calculated_concentration",
    "final_concentration", "concentration_unit", "qualifier_ratio_pass", "accuracy_percent", "flags",
    "calibration_range_status", "calibration_level_status", "calibration_replicate_count",
    "qc_status", "blank_status", "carryover_status", "dilution_status"};

const std::vector<std::string> quantification_types{
    "string", // analysis
    "string", // target_id
    "string", // role
    "string", // sample_type
    "integer", // calibration_level
    "real", // nominal_concentration
    "real", // dilution_factor
    "boolean", // exclude
    "string", // internal_standard_id
    "string", // normalization
    "integer", // chromatogram_index
    "integer", // peak_id
    "real", // peak_rt
    "real", // peak_rt_start
    "real", // peak_rt_end
    "real", // peak_area
    "real", // peak_height
    "integer", // eic_size
    "array", // eic_rt
    "array", // eic_intensity
    "integer", // qualifier_eic_size
    "array", // qualifier_eic_rt
    "array", // qualifier_eic_intensity
    "integer", // internal_standard_eic_size
    "array", // internal_standard_eic_rt
    "array", // internal_standard_eic_intensity
    "string", // quantifier_chromatogram_id
    "string", // qualifier_chromatogram_id
    "integer", // qualifier_chromatogram_index
    "integer", // qualifier_peak_id
    "real", // qualifier_peak_rt
    "real", // qualifier_peak_rt_start
    "real", // qualifier_peak_rt_end
    "real", // qualifier_peak_area
    "real", // qualifier_peak_height
    "real", // internal_standard_peak_rt
    "real", // internal_standard_peak_rt_start
    "real", // internal_standard_peak_rt_end
    "real", // internal_standard_peak_area
    "real", // internal_standard_peak_height
    "real", // qualifier_rt_error
    "integer", // qualifier_candidate_count
    "string", // candidate_peak_ids
    "string", // qualifier_candidate_peak_ids
    "string", // response_metric
    "real", // response
    "real", // internal_standard_response
    "real", // internal_standard_concentration
    "real", // response_ratio
    "real", // qualifier_response
    "real", // qualifier_ratio
    "string", // status
    "string", // quantifier_status
    "string", // internal_standard_status
    "integer", // candidate_count
    "string", // qualifier_status
    "boolean", // included
    "real", // back_calculated_concentration
    "real", // regression_concentration
    "real", // residual
    "real", // relative_residual
    "string", // exclusion_reason
    "real", // rt_error
    "real", // calculated_concentration
    "real", // final_concentration
    "string", // concentration_unit
    "boolean", // qualifier_ratio_pass
    "real", // accuracy_percent
    "string", // flags
    "string", // calibration_range_status
    "string", // calibration_level_status
    "integer", // calibration_replicate_count
    "string", // qc_status
    "string", // blank_status
    "string", // carryover_status
    "string" // dilution_status
};

void set_eic_columns(TypedRow &row, const std::string &prefix, const PeakRecord &peak)
{
    if (peak.eic_size)
        set_cell(row, quantification_columns, prefix + "_size", static_cast<std::int64_t>(*peak.eic_size));
    if (peak.has_eic_rt) {
        std::vector<sdk::TableBatchBuilder::ListCell> values;
        for (const auto value : peak.eic_rt) values.emplace_back(value);
        set_cell(row, quantification_columns, prefix + "_rt", std::move(values));
    }
    if (peak.has_eic_intensity) {
        std::vector<sdk::TableBatchBuilder::ListCell> values;
        for (const auto value : peak.eic_intensity) values.emplace_back(value);
        set_cell(row, quantification_columns, prefix + "_intensity", std::move(values));
    }
}

void set_peak_boundary_columns(TypedRow &row, const std::string &prefix, const PeakRecord &peak)
{
    if (peak.rt)
        set_cell(row, quantification_columns, prefix + "_rt", *peak.rt);
    if (peak.rt_start)
        set_cell(row, quantification_columns, prefix + "_rt_start", *peak.rt_start);
    if (peak.rt_end)
        set_cell(row, quantification_columns, prefix + "_rt_end", *peak.rt_end);
    if (peak.area)
        set_cell(row, quantification_columns, prefix + "_area", *peak.area);
    if (peak.height)
        set_cell(row, quantification_columns, prefix + "_height", *peak.height);
}

void copy_eic_columns(TypedRow &destination, const std::string &destination_prefix,
                      const TypedRow &source, const std::string &source_prefix)
{
    for (const auto *suffix : {"size", "rt", "intensity"})
        set_cell(destination, quantification_columns, destination_prefix + "_" + suffix,
                 get_cell(source, quantification_columns, source_prefix + "_" + suffix));
}

void copy_peak_boundary_columns(TypedRow &destination, const std::string &destination_prefix,
                                const TypedRow &source, const std::string &source_prefix)
{
    for (const auto *suffix : {"rt", "rt_start", "rt_end", "area", "height"})
        set_cell(destination, quantification_columns, destination_prefix + "_" + suffix,
                 get_cell(source, quantification_columns, source_prefix + "_" + suffix));
}

void set_channel_provenance(TypedRow &row, const std::string &prefix, const PeakRecord &peak)
{
    if (!peak.chromatogram_id.empty())
        set_cell(row, quantification_columns, prefix + "_chromatogram_id", peak.chromatogram_id);
}
}

std::vector<detail::TypedRow> extract_response_rows(sdk::PluginProjectAccess &access, const Json &parameters,
                           std::vector<Json> *method_output = nullptr,
                           const Json *inline_method = nullptr, const Json *inline_assignments = nullptr)
{
    std::string stage = "opening debug session";
    try
    {
    const auto debug_analysis = parameters.contains("debug_analysis") && parameters.at("debug_analysis").is_string()
        ? parameters.at("debug_analysis").get<std::string>() : std::string{};
    auto debug = sdk::DebugSession::open(
        "", "mass_spec.chromatograms.mrm_calibration_and_quantification", access.operation_instance(),
        sdk::DebugOptions{debug_analysis, 0.0, -1});
    const auto debug_line = [&](const std::string &message)
    {
        if (debug.enabled()) debug.write_line(message);
    };
    access.report_progress(0.0, "Quantification: loading input tables");
    stage = "reading mrm_quantification_method_result";
    debug_line("=== Quantification Debug Log ===");
    debug_line("Debug analysis: " + (debug_analysis.empty() ? std::string{"<all analyses>"} : debug_analysis));
    debug_line("Loading mrm_quantification_method_result");
    access.report_progress(0.01, "Quantification: reading method table");
    std::vector<Json> method;
    try
    {
        const auto rows = inline_method ? *inline_method : base::utils::read_control_rows(
            access, parameters, "mrm_quantification_method_result",
            {"target_id", "role", "internal_standard_id", "rt", "rt_tolerance", "response_metric",
             "normalization", "regression_model", "weighting", "intercept_mode", "replicate_mode",
             "quantifier_polarity", "quantifier_precursor_mz", "quantifier_product_mz",
             "quantifier_mz_tolerance_ppm", "qualifier_polarity", "qualifier_precursor_mz", "qualifier_product_mz",
             "qualifier_mz_tolerance_ppm", "expected_ratio", "ratio_tolerance", "enabled"}, "target_id");
        access.report_progress(0.02, "Quantification: method table read returned");
        if (!rows.is_array()) throw std::runtime_error("reader returned a non-array row set");
        for (const auto &row : rows)
        {
            if (!row.is_object()) throw std::runtime_error("reader returned a non-object method row");
            method.push_back(row);
        }
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument(std::string("reading mrm_quantification_method_result: ") + error.what());
    }
    debug_line("mrm_quantification_method_result rows: " + std::to_string(method.size()));
    access.report_progress(0.06, "Read quantification method table (" + std::to_string(method.size()) + " rows)");
    access.report_progress(0.08, "Loaded quantification method (" + std::to_string(method.size()) + " rows)");
    debug_line("Loading quantification sample assignments");
    stage = "reading quantification sample assignments";
    std::vector<Json> assignments;
    try
    {
        const auto rows = inline_assignments ? *inline_assignments : base::utils::read_control_rows(
            access, parameters, "quant_sample_assignments",
            {"analysis", "target_id", "sample_type", "calibration_level", "nominal_concentration", "dilution_factor", "exclude"}, "analysis");
        if (!rows.is_array()) throw std::runtime_error("reader returned a non-array row set");
        for (const auto &row : rows)
        {
            if (!row.is_object()) throw std::runtime_error("reader returned a non-object assignment row");
            assignments.push_back(row);
        }
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument(std::string("reading quantification sample assignments: ") + error.what());
    }
    debug_line("quantification sample assignment rows: " + std::to_string(assignments.size()));
    access.report_progress(0.12, "Read quantification assignment table (" + std::to_string(assignments.size()) + " rows)");
    access.report_progress(0.14, "Loaded quantification assignments (" + std::to_string(assignments.size()) + " rows)");
    std::map<std::string, Json> methods;
    for (const auto &row : method)
        if (row.value("enabled", true)) methods[row.value("target_id", std::string{})] = row;
    for (std::size_t i = 0; i < assignments.size(); ++i)
    {
        const auto target_id = assignments.at(i).value("target_id", std::string{});
        if (!target_id.empty() && methods.find(target_id) == methods.end())
            throw std::invalid_argument("quantification_analyses_result assignment " + std::to_string(i) +
                                        " references target_id not present in mrm_quantification_method_result: " + target_id);
    }

    debug_line("Validated enabled methods: " + std::to_string(methods.size()));
    stage = "counting chromatogram_peaks_result rows";
    access.report_progress(0.20, "Validated quantification method and assignments");
    std::map<std::pair<std::string, int>, std::vector<detail::PeakRecord>> peaks_by_chromatogram;
    std::set<std::string, std::less<>> available_analyses;
    std::set<std::string, std::less<>> assigned_analyses;
    for (const auto &assignment : assignments)
        assigned_analyses.insert(assignment.at("analysis").get<std::string>());
    const auto peak_table = base::utils::input_table(parameters, "chromatogram_peaks_result");
    const auto peak_count = access.count_rows(peak_table);
    debug_line("chromatogram_peaks_result input: " + peak_table + ", rows: " + std::to_string(peak_count));
    access.report_progress(0.25, "Reading chromatogram peak table (" + std::to_string(peak_count) + " rows)");
    stage = "reading chromatogram_peaks_result";
    const std::vector<std::string> quantification_peak_columns{
        "analysis", "chromatogram_index", "peak_id", "rt", "rt_start", "rt_end", "height", "raw_height",
        "area", "raw_area", "baseline_area", "width", "fwhm", "snr", "asymmetry", "sharpness", "plates",
        "number_points", "integration_algorithm", "integration_status", "manual_override", "chromatogram_id",
        "polarity", "precursor_mz", "product_mz", "activation_ce", "signal_type", "chromatogram_type",
        "detector", "channel", "wavelength_nm", "units", "eic_size", "eic_rt", "eic_intensity"};
    std::size_t peak_row_count = 0;
    try
    {
        access.read_typed_batches(peak_table, quantification_peak_columns,
            [&](const sdk::PluginProjectAccess::BatchView &batch) {
                const auto column = [&](const char *name) { return batch.column_index(name); };
                const auto analysis_col = column("analysis");
                const auto chromatogram_col = column("chromatogram_index");
                const auto peak_id_col = column("peak_id");
                const auto rt_col = column("rt");
                const auto rt_start_col = column("rt_start");
                const auto rt_end_col = column("rt_end");
                const auto height_col = column("height");
                const auto area_col = column("area");
                const auto polarity_col = column("polarity");
                const auto precursor_col = column("precursor_mz");
                const auto product_col = column("product_mz");
                const auto wavelength_col = column("wavelength_nm");
                const auto signal_col = column("signal_type");
                const auto chromatogram_type_col = column("chromatogram_type");
                const auto detector_col = column("detector");
                const auto chromatogram_id_col = column("chromatogram_id");
                const auto eic_size_col = column("eic_size");
                const auto eic_rt_col = column("eic_rt");
                const auto eic_intensity_col = column("eic_intensity");
                for (std::uint64_t row = 0; row < batch.row_count(); ++row)
                {
                    if (batch.is_null(analysis_col, row)) continue;
                    const auto analysis = std::string(batch.text(analysis_col, row));
                    available_analyses.insert(analysis);
                    if (!assigned_analyses.contains(analysis)) continue;
                    detail::PeakRecord peak;
                    peak.analysis = analysis;
                    if (!batch.is_null(chromatogram_id_col, row)) peak.chromatogram_id = batch.text(chromatogram_id_col, row);
                    if (!batch.is_null(chromatogram_col, row)) peak.chromatogram_index = batch.integer(chromatogram_col, row);
                    if (!batch.is_null(peak_id_col, row)) peak.peak_id = batch.integer(peak_id_col, row);
                    if (!batch.is_null(rt_col, row)) peak.rt = batch.real(rt_col, row);
                    if (!batch.is_null(rt_start_col, row)) peak.rt_start = batch.real(rt_start_col, row);
                    if (!batch.is_null(rt_end_col, row)) peak.rt_end = batch.real(rt_end_col, row);
                    if (!batch.is_null(height_col, row)) peak.height = batch.real(height_col, row);
                    if (!batch.is_null(area_col, row)) peak.area = batch.real(area_col, row);
                    if (!batch.is_null(polarity_col, row)) peak.polarity = batch.integer(polarity_col, row);
                    if (!batch.is_null(precursor_col, row)) peak.precursor_mz = batch.real(precursor_col, row);
                    if (!batch.is_null(product_col, row)) peak.product_mz = batch.real(product_col, row);
                    if (!batch.is_null(wavelength_col, row)) peak.wavelength_nm = batch.real(wavelength_col, row);
                    if (!batch.is_null(signal_col, row)) peak.signal_type = batch.text(signal_col, row);
                    if (!batch.is_null(chromatogram_type_col, row)) peak.chromatogram_type = batch.text(chromatogram_type_col, row);
                    if (!batch.is_null(detector_col, row)) peak.detector = batch.text(detector_col, row);
                    if (!batch.is_null(eic_size_col, row)) peak.eic_size = batch.integer(eic_size_col, row);
                    peak.has_eic_rt = !batch.is_null(eic_rt_col, row);
                    peak.has_eic_intensity = !batch.is_null(eic_intensity_col, row);
                    if (peak.has_eic_rt && batch.is_list(eic_rt_col))
                        for (std::uint64_t item = 0; item < batch.list_size(eic_rt_col, row); ++item)
                            if (!batch.list_is_null(eic_rt_col, row, item)) peak.eic_rt.push_back(batch.list_real(eic_rt_col, row, item));
                    if (peak.has_eic_intensity && batch.is_list(eic_intensity_col))
                        for (std::uint64_t item = 0; item < batch.list_size(eic_intensity_col, row); ++item)
                            if (!batch.list_is_null(eic_intensity_col, row, item)) peak.eic_intensity.push_back(batch.list_real(eic_intensity_col, row, item));
                    const auto key = std::make_pair(peak.analysis, static_cast<int>(peak.chromatogram_index.value_or(0)));
                    peaks_by_chromatogram[key].push_back(std::move(peak));
                    ++peak_row_count;
                }
            });
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument(std::string("reading chromatogram_peaks_result: ") + error.what());
    }
    debug_line("Peak table snapshot returned: rows=" + std::to_string(peak_row_count) +
               ", retained chromatograms=" + std::to_string(peaks_by_chromatogram.size()));
    access.report_progress(0.60, "Peak table read completed (" + std::to_string(peak_row_count) +
                           " rows; " + std::to_string(peaks_by_chromatogram.size()) +
                           " chromatograms retained)");
    access.report_progress(0.62, "Selecting quantification peaks from indexed chromatogram metadata");
    stage = "selecting quantification peaks";
    std::map<std::string, std::size_t> result_indices;
    std::vector<detail::TypedRow> output;
    std::size_t processed_assignments = 0;
    std::size_t skipped_water_blanks = 0;
    for (const auto &assignment : assignments)
    {
        const auto analysis = assignment.value("analysis", std::string{});
        const auto target_id = assignment.value("target_id", std::string{});
        if (detail::is_water_blank(assignment))
        {
            ++skipped_water_blanks;
            continue;
        }
        try
        {
            const auto method_it = methods.find(target_id);
            if (method_it == methods.end()) continue;
            const auto &target = method_it->second;
            auto quantifier = detail::select_peak(target, "quantifier", analysis, peaks_by_chromatogram);
            if (!available_analyses.contains(analysis)) quantifier.status = "analysis_not_found";
            if (debug.enabled() && (debug_analysis.empty() || debug_analysis == analysis))
                debug_line("Analysis " + analysis + ", target " + target_id + ": quantifier=" + quantifier.status +
                           ", candidates=" + std::to_string(quantifier.candidates));
        detail::TypedRow row(detail::quantification_columns.size(), std::monostate{});
        const auto role = target.value("role", std::string{});
        const auto normalization = target.value("normalization", std::string{"none"});
        detail::set_cell(row, detail::quantification_columns, "analysis", analysis);
        detail::set_cell(row, detail::quantification_columns, "target_id", target_id);
        detail::set_cell(row, detail::quantification_columns, "role", role);
        detail::set_cell(row, detail::quantification_columns, "sample_type", assignment.value("sample_type", std::string{}));
        if (assignment.contains("calibration_level") && !assignment.at("calibration_level").is_null())
            detail::set_cell(row, detail::quantification_columns, "calibration_level", assignment.at("calibration_level").get<std::int64_t>());
        if (assignment.contains("nominal_concentration") && !assignment.at("nominal_concentration").is_null())
            detail::set_cell(row, detail::quantification_columns, "nominal_concentration", assignment.at("nominal_concentration").get<double>());
        detail::set_cell(row, detail::quantification_columns, "dilution_factor", assignment.value("dilution_factor", 1.0));
        detail::set_cell(row, detail::quantification_columns, "exclude", assignment.value("exclude", false));
        if (target.contains("internal_standard_id") && !target.at("internal_standard_id").is_null())
            detail::set_cell(row, detail::quantification_columns, "internal_standard_id", target.at("internal_standard_id").get<std::string>());
        detail::set_cell(row, detail::quantification_columns, "normalization", normalization);
        detail::set_cell(row, detail::quantification_columns, "response_metric", target.value("response_metric", std::string{"area"}));
        detail::set_cell(row, detail::quantification_columns, "status", quantifier.status);
        detail::set_cell(row, detail::quantification_columns, "quantifier_status", quantifier.status);
        detail::set_cell(row, detail::quantification_columns, "candidate_peak_ids",
                         detail::candidate_peak_ids_text(quantifier));
        detail::set_cell(row, detail::quantification_columns, "internal_standard_status",
            role == "analyte" && normalization == "internal_standard" ? std::string("not_evaluated") :
            role == "internal_standard" ? std::string("not_applicable") : std::string("not_required"));
        detail::set_cell(row, detail::quantification_columns, "candidate_count", static_cast<std::int64_t>(quantifier.candidates));
        detail::set_cell(row, detail::quantification_columns, "qualifier_status", std::string("not_configured"));
        const auto sample_type = assignment.value("sample_type", std::string{});
        detail::set_cell(row, detail::quantification_columns, "calibration_range_status", std::string("not_applicable"));
        detail::set_cell(row, detail::quantification_columns, "calibration_level_status",
                         sample_type == "calibrator" ? std::string("not_evaluated") : std::string("not_applicable"));
        detail::set_cell(row, detail::quantification_columns, "qc_status",
                         sample_type == "qc" ? std::string("not_evaluated") : std::string("not_applicable"));
        detail::set_cell(row, detail::quantification_columns, "blank_status",
                         sample_type == "blank" ? std::string("not_evaluated") : std::string("not_applicable"));
        detail::set_cell(row, detail::quantification_columns, "carryover_status",
                         sample_type == "blank" ? std::string("not_evaluated") : std::string("not_applicable"));
        const auto dilution_factor = assignment.value("dilution_factor", 1.0);
        detail::set_cell(row, detail::quantification_columns, "dilution_status",
                         role != "analyte" ? std::string("not_applicable") :
                         dilution_factor == 1.0 ? std::string("not_applied") : std::string("applied"));
        if (quantifier.status == "matched")
        {
            detail::set_cell(row, detail::quantification_columns, "chromatogram_index", static_cast<std::int64_t>(quantifier.peak.chromatogram_index.value_or(0)));
            detail::set_cell(row, detail::quantification_columns, "peak_id", static_cast<std::int64_t>(quantifier.peak.peak_id.value_or(0)));
            detail::set_peak_boundary_columns(row, "peak", quantifier.peak);
            detail::set_channel_provenance(row, "quantifier", quantifier.peak);
            detail::set_eic_columns(row, "eic", quantifier.peak);
            detail::set_cell(row, detail::quantification_columns, "response", detail::response_value(quantifier.peak, target));
        }
        if (detail::has_value(target, "qualifier_precursor_mz") &&
            detail::has_value(target, "qualifier_product_mz"))
        {
            auto qualifier = detail::select_peak(target, "qualifier", analysis, peaks_by_chromatogram);
            if (!available_analyses.contains(analysis)) qualifier.status = "analysis_not_found";
            if (debug.enabled() && (debug_analysis.empty() || debug_analysis == analysis))
                debug_line("Analysis " + analysis + ", target " + target_id + ": qualifier=" + qualifier.status +
                           ", candidates=" + std::to_string(qualifier.candidates));
            detail::set_cell(row, detail::quantification_columns, "qualifier_status", qualifier.status);
            detail::set_cell(row, detail::quantification_columns, "qualifier_candidate_count",
                             static_cast<std::int64_t>(qualifier.candidates));
            detail::set_cell(row, detail::quantification_columns, "qualifier_candidate_peak_ids",
                             detail::candidate_peak_ids_text(qualifier));
            if (qualifier.status == "matched")
            {
                detail::set_channel_provenance(row, "qualifier", qualifier.peak);
                detail::set_cell(row, detail::quantification_columns, "qualifier_chromatogram_index",
                                 static_cast<std::int64_t>(qualifier.peak.chromatogram_index.value_or(0)));
                detail::set_cell(row, detail::quantification_columns, "qualifier_peak_id",
                                 static_cast<std::int64_t>(qualifier.peak.peak_id.value_or(0)));
                detail::set_peak_boundary_columns(row, "qualifier_peak", qualifier.peak);
                if (detail::has_value(target, "rt") && qualifier.peak.rt)
                    detail::set_cell(row, detail::quantification_columns, "qualifier_rt_error",
                                     *qualifier.peak.rt - detail::number_value(target, "rt"));
                detail::set_eic_columns(row, "qualifier_eic", qualifier.peak);
                const auto qualifier_response = detail::response_value(qualifier.peak, target);
                detail::set_cell(row, detail::quantification_columns, "qualifier_response", qualifier_response);
                const auto response = detail::row_number(row, detail::quantification_columns, "response");
                if (std::isfinite(response) && response != 0.0)
                {
                    const auto ratio = qualifier_response / response;
                    detail::set_cell(row, detail::quantification_columns, "qualifier_ratio", ratio);
                    if (detail::has_value(target, "expected_ratio") && detail::has_value(target, "ratio_tolerance"))
                        detail::set_cell(row, detail::quantification_columns, "qualifier_status",
                            std::string(std::abs(ratio - detail::number_value(target, "expected_ratio")) <=
                            detail::number_value(target, "ratio_tolerance") ? "pass" : "ratio_out_of_range"));
                }
            }
        }
            result_indices[analysis + "\n" + target_id] = output.size();
            output.push_back(std::move(row));
            ++processed_assignments;
            if (processed_assignments % 16 == 0 || processed_assignments == assignments.size())
            {
                access.report_progress(
                    0.62 + 0.18 * static_cast<double>(processed_assignments) /
                        static_cast<double>(std::max<std::size_t>(assignments.size(), 1)),
                    "Selecting quantification peaks (assignment " + std::to_string(processed_assignments) +
                        "/" + std::to_string(assignments.size()) + ")");
            }
        }
        catch (const std::exception &error)
        {
            throw std::invalid_argument("response extraction for analysis '" + analysis +
                                        "' target '" + target_id + "': " + error.what());
        }
    }
    try
    {
        debug_line("Peak selection completed; output rows: " + std::to_string(output.size()) +
                   ", Wasser blanks skipped: " + std::to_string(skipped_water_blanks));
        access.report_progress(0.82, "Calculating internal-standard responses");
        for (auto &row : output)
        {
            if (detail::row_text(row, detail::quantification_columns, "normalization") != "internal_standard") continue;
            const auto is_id = detail::row_text(row, detail::quantification_columns, "internal_standard_id");
            const auto analysis = detail::row_text(row, detail::quantification_columns, "analysis");
            if (is_id.empty() || detail::row_text(row, detail::quantification_columns, "role") != "analyte") continue;
            const auto is_it = result_indices.find(analysis + "\n" + is_id);
            if (is_it == result_indices.end())
            {
                detail::set_cell(row, detail::quantification_columns, "internal_standard_status", std::string("not_assigned"));
                if (detail::row_text(row, detail::quantification_columns, "quantifier_status") == "matched")
                    detail::set_cell(row, detail::quantification_columns, "status", std::string("internal_standard_not_assigned"));
                continue;
            }
            const auto &is_row = output.at(is_it->second);
            const auto is_status = detail::row_text(is_row, detail::quantification_columns, "quantifier_status");
            if (is_status != "matched")
            {
                detail::set_cell(row, detail::quantification_columns, "internal_standard_status", is_status);
                if (detail::row_text(row, detail::quantification_columns, "quantifier_status") == "matched")
                    detail::set_cell(row, detail::quantification_columns, "status", "internal_standard_" + is_status);
                continue;
            }
            detail::set_cell(row, detail::quantification_columns, "internal_standard_status", std::string("matched"));
            const auto is_response = detail::row_number(is_row, detail::quantification_columns, "response");
            const auto is_concentration = detail::row_number(is_row, detail::quantification_columns, "nominal_concentration");
            detail::set_cell(row, detail::quantification_columns, "internal_standard_response", is_response);
            detail::set_cell(row, detail::quantification_columns, "internal_standard_concentration", is_concentration);
            detail::copy_eic_columns(row, "internal_standard_eic", is_row, "eic");
            detail::copy_peak_boundary_columns(row, "internal_standard_peak", is_row, "peak");
            const auto response = detail::row_number(row, detail::quantification_columns, "response");
            if (!std::isfinite(is_concentration) || is_concentration <= 0.0)
            {
                detail::set_cell(row, detail::quantification_columns, "internal_standard_status", std::string("invalid_concentration"));
                detail::set_cell(row, detail::quantification_columns, "status", std::string("internal_standard_invalid_concentration"));
                continue;
            }
            if (!std::isfinite(response) || response == 0.0) continue;
            if (is_response == 0.0) { detail::set_cell(row, detail::quantification_columns, "status", std::string("internal_standard_zero_response")); continue; }
            detail::set_cell(row, detail::quantification_columns, "response_ratio", response / is_response);
        }
        std::vector<detail::TypedRow> analyte_responses;
        analyte_responses.reserve(output.size());
        for (auto &row : output)
            if (detail::row_text(row, detail::quantification_columns, "role") != "internal_standard")
                analyte_responses.push_back(std::move(row));
        output = std::move(analyte_responses);
        debug_line("Internal-standard response calculation completed; published rows: " + std::to_string(output.size()));
        stage = "assembling quantification_table";
        access.report_progress(0.90, "Quantification response rows assembled; continuing calibration");
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument(std::string("response table assembly: ") + error.what());
    }
    debug_line("=== End Quantification Response Extraction Debug Log ===");
    if (debug.enabled())
        access.emit_result("quantification_debug_result", Json{
            {"schema", "streamfind.mass_spec.chromatograms.mrm_calibration_and_quantification_debug/v1"},
            {"enabled", true},
            {"operation", "mass_spec.chromatograms.mrm_calibration_and_quantification"},
            {"analysis", debug_analysis},
            {"log_text", debug.text()}}.dump());
    if (method_output != nullptr) *method_output = method;
    return output;
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument("mass_spec.chromatograms.mrm_calibration_and_quantification response extraction at " + stage + ": " + error.what());
    }
}

namespace detail
{
struct CalibrationFit
{
    TypedRow model;
    std::vector<TypedRow> points;
};

const std::vector<std::string> calibration_model_columns{
    "target_id", "model", "weighting", "intercept_mode", "coefficient_0", "coefficient_1",
    "coefficient_2", "coefficient_3", "r_squared", "adjusted_r_squared", "rmse", "n_points", "range_min", "range_max",
    "calibration_limit_min", "calibration_limit_max", "distinct_levels", "min_replicates_per_level",
    "max_replicates_per_level", "replicate_mode", "replicate_status", "calibration_acceptance_status",
    "plugin_status", "monotonicity_status", "fit_status"};
const std::vector<std::string> calibration_model_types{
    "string", "string", "string", "string", "real", "real", "real", "real", "real", "real", "real", "integer",
    "real", "real", "real", "real", "integer", "integer", "integer", "string", "string", "string", "string", "string", "string"};
const std::vector<std::string> mrm_calibration_columns = [] {
    auto columns = quantification_columns;
    columns.push_back("calibration_id");
    return columns;
}();
const std::vector<std::string> mrm_calibration_types = [] {
    auto types = quantification_types;
    types.push_back("string");
    return types;
}();
const std::vector<std::string> mrm_calibration_models_columns = [] {
    std::vector<std::string> columns{"calibration_id", "method_signature", "transition_tolerance_ppm"};
    columns.insert(columns.end(), calibration_model_columns.begin(), calibration_model_columns.end());
    return columns;
}();
const std::vector<std::string> mrm_calibration_models_types = [] {
    std::vector<std::string> types{"string", "string", "real"};
    types.insert(types.end(), calibration_model_types.begin(), calibration_model_types.end());
    return types;
}();
const std::vector<std::string> calibration_point_columns{
    "target_id", "analysis", "peak_id", "calibration_level", "nominal_concentration", "regression_concentration", "dilution_factor", "response",
    "internal_standard_response", "internal_standard_concentration", "response_ratio", "included", "back_calculated_concentration", "residual",
    "relative_residual", "exclusion_reason", "replicate_count", "level_status"};
const std::vector<std::string> calibration_point_types{
    "string", "string", "integer", "integer", "real", "real", "real", "real", "real", "real", "real", "boolean", "real", "real", "real", "string", "integer", "string"};

double regression_concentration(const TypedRow &row, const Json &method)
{
    const auto concentration = row_number(row, quantification_columns, "nominal_concentration");
    const auto dilution = row_number(row, quantification_columns, "dilution_factor", 1.0);
    if (!std::isfinite(concentration) || !std::isfinite(dilution) || dilution <= 0.0)
        return std::numeric_limits<double>::quiet_NaN();
    auto denominator = dilution;
    if (text_value(method, "normalization") == "internal_standard")
    {
        const auto is_concentration = row_number(row, quantification_columns, "internal_standard_concentration");
        if (!std::isfinite(is_concentration) || is_concentration <= 0.0)
            return std::numeric_limits<double>::quiet_NaN();
        denominator *= is_concentration;
    }
    return concentration / denominator;
}

double response_for_calibration(const TypedRow &row, const Json &method)
{
    const auto normalization = text_value(method, "normalization");
    return normalization == "internal_standard"
        ? row_number(row, quantification_columns, "response_ratio")
        : row_number(row, quantification_columns, "response");
}

std::string calibration_exclusion_reason(const TypedRow &row, const Json &method)
{
    if (row_text(row, quantification_columns, "role") != "analyte") return "not_analyte";
    if (row_text(row, quantification_columns, "sample_type") != "calibrator") return "not_calibrator";
    if (row_boolean(row, quantification_columns, "exclude")) return "excluded_by_assignment";
    if (!std::isfinite(row_number(row, quantification_columns, "nominal_concentration"))) return "missing_nominal_concentration";
    if (row_text(row, quantification_columns, "status") != "matched") return "response_status_" + row_text(row, quantification_columns, "status");
    if (text_value(method, "normalization") == "internal_standard" &&
        row_text(row, quantification_columns, "internal_standard_status") != "matched")
        return "internal_standard_" + row_text(row, quantification_columns, "internal_standard_status");
    const auto concentration = regression_concentration(row, method);
    const auto model = text_value(method, "regression_model");
    const auto response = response_for_calibration(row, method);
    if (!std::isfinite(concentration)) return "invalid_regression_concentration";
    if ((model == "wagner" || model == "power") && concentration <= 0.0)
        return "nonpositive_concentration_log_model";
    if ((model == "wagner" || model == "power") && (!std::isfinite(response) || response <= 0.0))
        return "nonpositive_response_log_model";
    if (!std::isfinite(response) || response < 0.0)
        return "invalid_response";
    const auto weighting = text_value(method, "weighting");
    if (weighting == "ln x" && concentration < 0.0) return "negative_concentration_log_weight";
    if (weighting == "ln y" && response < 0.0) return "negative_response_log_weight";
    return {};
}

std::vector<Json> read_quantification_method(sdk::PluginProjectAccess &access, const Json &parameters)
{
    const auto rows = base::utils::read_control_rows(
        access, parameters, "mrm_quantification_method_result",
        {"target_id", "role", "normalization", "regression_model", "weighting",
         "intercept_mode", "replicate_mode", "rt", "enabled", "expected_ratio", "ratio_tolerance"}, "target_id");
    if (!rows.is_array())
        throw std::invalid_argument("mrm_quantification_method_result reader returned a non-array row set");
    std::vector<Json> result;
    result.reserve(rows.size());
    for (const auto &row : rows)
    {
        if (!row.is_object())
            throw std::invalid_argument("mrm_quantification_method_result reader returned a non-object row");
        result.push_back(row);
    }
    return result;
}

std::map<std::string, Json> enabled_methods(const std::vector<Json> &rows)
{
    std::map<std::string, Json> result;
    for (const auto &row : rows)
        if (row.value("enabled", true)) result[text_value(row, "target_id")] = row;
    return result;
}

CalibrationFit fit_target(const std::string &target_id, const Json &method,
                          std::vector<TypedRow> &responses, const int minimum_points)
{
    const auto model = method.value("regression_model", std::string{"linear"});
    if (model != "linear" && model != "linear_through_zero" && model != "mean_response_factor" &&
        model != "quadratic" && model != "power" && model != "wagner" && model != "hill")
        throw std::invalid_argument("quantification target '" + target_id +
                                    "' requests unsupported regression model '" + model +
                                    "'; supported models are linear, linear_through_zero, mean_response_factor, quadratic, power, wagner, and hill");

    CalibrationFit result;
    result.model.resize(calibration_model_columns.size(), std::monostate{});
    set_cell(result.model, calibration_model_columns, "target_id", target_id);
    const auto weighting = method.value("weighting", std::string{"none"});
    const auto intercept_mode = method.value("intercept_mode", std::string{"free"});
    set_cell(result.model, calibration_model_columns, "model", model);
    set_cell(result.model, calibration_model_columns, "weighting", weighting);
    set_cell(result.model, calibration_model_columns, "intercept_mode", intercept_mode);
    set_cell(result.model, calibration_model_columns, "n_points", std::int64_t{0});
    set_cell(result.model, calibration_model_columns, "plugin_status", std::string("not_applicable"));
    set_cell(result.model, calibration_model_columns, "monotonicity_status", std::string("unknown"));
    set_cell(result.model, calibration_model_columns, "fit_status", std::string("insufficient_data"));
    set_cell(result.model, calibration_model_columns, "replicate_mode",
             method.value("replicate_mode", std::string{"individual"}));
    set_cell(result.model, calibration_model_columns, "replicate_status", std::string("not_evaluated"));
    set_cell(result.model, calibration_model_columns, "calibration_acceptance_status", std::string("not_evaluated"));

    std::vector<calibration::LinearPoint> valid;
    std::map<double, std::vector<double>> responses_by_level;
    std::vector<std::size_t> included_rows;
    for (std::size_t row_index = 0; row_index < responses.size(); ++row_index)
    {
        auto &row = responses[row_index];
        if (row_text(row, quantification_columns, "target_id") != target_id) continue;
        TypedRow point(calibration_point_columns.size(), std::monostate{});
        set_cell(point, calibration_point_columns, "target_id", target_id);
        set_cell(point, calibration_point_columns, "analysis", row_text(row, quantification_columns, "analysis"));
        const auto peak_id = row_number(row, quantification_columns, "peak_id");
        if (std::isfinite(peak_id)) set_cell(point, calibration_point_columns, "peak_id", static_cast<std::int64_t>(peak_id));
        const auto level = row_number(row, quantification_columns, "calibration_level");
        if (std::isfinite(level)) set_cell(point, calibration_point_columns, "calibration_level", static_cast<std::int64_t>(level));
        for (const auto *field : {"nominal_concentration", "internal_standard_concentration", "dilution_factor", "response", "internal_standard_response", "response_ratio"}) {
            const auto value = row_number(row, quantification_columns, field);
            if (std::isfinite(value)) set_cell(point, calibration_point_columns, field, value);
        }
        const auto regression_x = regression_concentration(row, method);
        if (std::isfinite(regression_x))
            set_cell(point, calibration_point_columns, "regression_concentration", regression_x);
        set_cell(point, calibration_point_columns, "included", false);
        const auto reason = calibration_exclusion_reason(row, method);
        if (!reason.empty())
        {
            set_cell(point, calibration_point_columns, "exclusion_reason", reason);
            set_cell(point, calibration_point_columns, "level_status", std::string("excluded"));
            result.points.push_back(std::move(point));
            continue;
        }
        const auto x = regression_x;
        const auto y = response_for_calibration(row, method);
        set_cell(point, calibration_point_columns, "regression_concentration", x);
        set_cell(point, calibration_point_columns, "included", true);
        set_cell(point, calibration_point_columns, "level_status", std::string("included"));
        included_rows.push_back(row_index);
        valid.push_back({x, y});
        responses_by_level[x].push_back(y);
        result.points.push_back(std::move(point));
    }

    for (auto &point : result.points)
    {
        const auto x = row_number(point, calibration_point_columns, "regression_concentration");
        const auto level = responses_by_level.find(x);
        if (level != responses_by_level.end())
            set_cell(point, calibration_point_columns, "replicate_count",
                     static_cast<std::int64_t>(level->second.size()));
        else
            set_cell(point, calibration_point_columns, "replicate_count", std::int64_t{0});
    }

    std::vector<calibration::LinearPoint> fit_points;
    const auto replicate_mode = method.value("replicate_mode", std::string{"individual"});
    if (replicate_mode == "average_by_level")
    {
        for (const auto &[x, values] : responses_by_level)
        {
            const auto sum = std::accumulate(values.begin(), values.end(), 0.0);
            fit_points.push_back({x, sum / static_cast<double>(values.size())});
        }
    }
    else
        fit_points = valid;
    const auto distinct_levels = static_cast<std::int64_t>(responses_by_level.size());
    const auto min_replicates = responses_by_level.empty() ? 0 :
        static_cast<std::int64_t>(std::min_element(responses_by_level.begin(), responses_by_level.end(),
            [](const auto &left, const auto &right) { return left.second.size() < right.second.size(); })->second.size());
    const auto max_replicates = responses_by_level.empty() ? 0 :
        static_cast<std::int64_t>(std::max_element(responses_by_level.begin(), responses_by_level.end(),
            [](const auto &left, const auto &right) { return left.second.size() < right.second.size(); })->second.size());
    set_cell(result.model, calibration_model_columns, "distinct_levels", distinct_levels);
    set_cell(result.model, calibration_model_columns, "min_replicates_per_level", min_replicates);
    set_cell(result.model, calibration_model_columns, "max_replicates_per_level", max_replicates);
    set_cell(result.model, calibration_model_columns, "replicate_status",
             responses_by_level.empty() ? std::string("no_valid_levels") :
             replicate_mode == "average_by_level" ? std::string("replicates_averaged_by_level") :
             min_replicates > 1 ? std::string("replicates_retained") : std::string("single_observation_per_level"));

    auto options = calibration::LinearFitOptions{weighting, intercept_mode};
    if (model == "linear_through_zero") options.intercept_mode = "forced_zero";
    std::optional<calibration::LinearFit> linear_fit;
    std::optional<calibration::QuadraticFit> quadratic_fit;
    std::optional<calibration::WagnerFit> wagner_fit;
    std::optional<calibration::PowerFit> power_fit;
    std::optional<calibration::HillFit> hill_fit;
    if (model == "linear" || model == "linear_through_zero")
        linear_fit = calibration::fit_linear(fit_points, minimum_points, options);
    else if (model == "mean_response_factor")
        linear_fit = calibration::fit_mean_response_factor(fit_points, minimum_points, options);
    else if (model == "quadratic")
        quadratic_fit = calibration::fit_quadratic(fit_points, minimum_points, options);
    else if (model == "wagner")
        wagner_fit = calibration::fit_wagner(fit_points, minimum_points, options);
    else if (model == "power")
        power_fit = calibration::fit_power(fit_points, minimum_points, options);
    else if (model == "hill")
        hill_fit = calibration::fit_hill(fit_points, minimum_points, options);

    const auto fit_status = linear_fit ? linear_fit->status : quadratic_fit ? quadratic_fit->status :
        wagner_fit ? wagner_fit->status : power_fit ? power_fit->status : hill_fit->status;
    const auto point_count = linear_fit ? linear_fit->n_points : quadratic_fit ? quadratic_fit->n_points :
        wagner_fit ? wagner_fit->n_points : power_fit ? power_fit->n_points : hill_fit->n_points;
    auto coefficient_0 = linear_fit ? linear_fit->intercept : quadratic_fit ? quadratic_fit->coefficient_0 :
        wagner_fit ? wagner_fit->coefficient_0 : power_fit ? power_fit->coefficient_0 : hill_fit->coefficient_0;
    auto coefficient_1 = linear_fit ? linear_fit->slope : quadratic_fit ? quadratic_fit->coefficient_1 :
        wagner_fit ? wagner_fit->coefficient_1 : power_fit ? power_fit->coefficient_1 : hill_fit->coefficient_1;
    auto coefficient_2 = quadratic_fit ? quadratic_fit->coefficient_2 : wagner_fit ? wagner_fit->coefficient_2 :
        hill_fit ? hill_fit->coefficient_2 : 0.0;
    auto coefficient_3 = hill_fit ? hill_fit->coefficient_3 : 0.0;
    const auto fit_r_squared = linear_fit ? linear_fit->r_squared : quadratic_fit ? quadratic_fit->r_squared :
        wagner_fit ? wagner_fit->r_squared : power_fit ? power_fit->r_squared : hill_fit->r_squared;
    const auto fit_adjusted_r_squared = linear_fit ? linear_fit->adjusted_r_squared :
        quadratic_fit ? quadratic_fit->adjusted_r_squared : wagner_fit ? wagner_fit->adjusted_r_squared :
        power_fit ? power_fit->adjusted_r_squared : hill_fit->adjusted_r_squared;
    const auto fit_rmse = linear_fit ? linear_fit->rmse : quadratic_fit ? quadratic_fit->rmse :
        wagner_fit ? wagner_fit->rmse : power_fit ? power_fit->rmse : hill_fit->rmse;
    const auto monotonicity = linear_fit ? linear_fit->monotonicity_status :
        quadratic_fit ? quadratic_fit->monotonicity_status : wagner_fit ? wagner_fit->monotonicity_status :
        power_fit ? power_fit->monotonicity_status : hill_fit->monotonicity_status;
    const auto observed_min = linear_fit ? linear_fit->range_min : quadratic_fit ? quadratic_fit->range_min :
        wagner_fit ? wagner_fit->range_min : power_fit ? power_fit->range_min : hill_fit->range_min;
    const auto observed_max = linear_fit ? linear_fit->range_max : quadratic_fit ? quadratic_fit->range_max :
        wagner_fit ? wagner_fit->range_max : power_fit ? power_fit->range_max : hill_fit->range_max;
    set_cell(result.model, calibration_model_columns, "fit_status", fit_status);
    const auto effective_min = observed_min;
    const auto effective_max = observed_max;
    set_cell(result.model, calibration_model_columns, "calibration_limit_min", effective_min);
    set_cell(result.model, calibration_model_columns, "calibration_limit_max", effective_max);
    if (linear_fit) { linear_fit->range_min = effective_min; linear_fit->range_max = effective_max; }
    if (quadratic_fit) { quadratic_fit->range_min = effective_min; quadratic_fit->range_max = effective_max; }
    if (wagner_fit) { wagner_fit->range_min = effective_min; wagner_fit->range_max = effective_max; }
    if (power_fit) { power_fit->range_min = effective_min; power_fit->range_max = effective_max; }
    if (hill_fit) { hill_fit->range_min = effective_min; hill_fit->range_max = effective_max; }
    set_cell(result.model, calibration_model_columns, "calibration_acceptance_status",
             fit_status != "ok" ? fit_status : monotonicity == "increasing" ? std::string("accepted") : monotonicity);
    set_cell(result.model, calibration_model_columns, "monotonicity_status", monotonicity);
    if (wagner_fit) set_cell(result.model, calibration_model_columns, "plugin_status", wagner_fit->plugin_status);
    if (point_count > 0)
    {
        set_cell(result.model, calibration_model_columns, "coefficient_0", coefficient_0);
        set_cell(result.model, calibration_model_columns, "coefficient_1", coefficient_1);
        set_cell(result.model, calibration_model_columns, "coefficient_2", coefficient_2);
        set_cell(result.model, calibration_model_columns, "coefficient_3", coefficient_3);
        set_cell(result.model, calibration_model_columns, "r_squared", fit_r_squared);
        set_cell(result.model, calibration_model_columns, "adjusted_r_squared", fit_adjusted_r_squared);
        set_cell(result.model, calibration_model_columns, "rmse", fit_rmse);
        set_cell(result.model, calibration_model_columns, "n_points", static_cast<std::int64_t>(point_count));
        set_cell(result.model, calibration_model_columns, "range_min", effective_min);
        set_cell(result.model, calibration_model_columns, "range_max", effective_max);
    }
    if (fit_status != "ok") return result;
    for (auto &point : result.points)
    {
        if (!row_boolean(point, calibration_point_columns, "included")) continue;
        const auto x = row_number(point, calibration_point_columns, "regression_concentration");
        const auto y = text_value(method, "normalization") == "internal_standard"
            ? row_number(point, calibration_point_columns, "response_ratio")
            : row_number(point, calibration_point_columns, "response");
        calibration::InverseResult inverse;
        double predicted = std::numeric_limits<double>::quiet_NaN();
        if (linear_fit)
        {
            inverse = calibration::inverse_linear(*linear_fit, y);
            predicted = calibration::predict_linear(*linear_fit, x);
        }
        else if (quadratic_fit)
        {
            inverse = calibration::inverse_quadratic(*quadratic_fit, y);
            predicted = calibration::predict_quadratic(*quadratic_fit, x);
        }
        else if (wagner_fit)
        {
            inverse = calibration::inverse_wagner(*wagner_fit, y);
            predicted = calibration::predict_wagner(*wagner_fit, x);
        }
        else if (power_fit)
        {
            inverse = calibration::inverse_power(*power_fit, y);
            predicted = calibration::predict_power(*power_fit, x);
        }
        else if (hill_fit)
        {
            inverse = calibration::inverse_hill(*hill_fit, y);
            predicted = calibration::predict_hill(*hill_fit, x);
        }
        const auto dilution = row_number(point, calibration_point_columns, "dilution_factor", 1.0);
        const auto is_concentration = text_value(method, "normalization") == "internal_standard"
            ? row_number(point, calibration_point_columns, "internal_standard_concentration") : 1.0;
        const auto concentration_scale = dilution * is_concentration;
        const auto back_calculated = inverse.concentration * concentration_scale;
        set_cell(point, calibration_point_columns, "back_calculated_concentration", back_calculated);
        const auto residual = y - predicted;
        set_cell(point, calibration_point_columns, "residual", residual);
        const auto nominal = row_number(point, calibration_point_columns, "nominal_concentration");
        if (nominal != 0.0)
            set_cell(point, calibration_point_columns, "relative_residual", 100.0 * (back_calculated - nominal) / nominal);
    }
    for (const auto index : included_rows) {
        const auto point = std::find_if(result.points.begin(), result.points.end(), [&](const TypedRow &candidate) {
            return row_text(candidate, calibration_point_columns, "analysis") == row_text(responses[index], quantification_columns, "analysis");
        });
        if (point == result.points.end()) continue;
        for (const auto *field : {"included", "back_calculated_concentration", "residual", "relative_residual", "exclusion_reason"}) {
            set_cell(responses[index], quantification_columns, field,
                     get_cell(*point, calibration_point_columns, field));
        }
        set_cell(responses[index], quantification_columns, "calibration_replicate_count",
                 get_cell(*point, calibration_point_columns, "replicate_count"));
        set_cell(responses[index], quantification_columns, "calibration_level_status",
                 get_cell(*point, calibration_point_columns, "level_status"));
    }
    return result;
}

}

namespace detail
{
std::pair<std::vector<TypedRow>, std::vector<TypedRow>> fit_quantification_calibration(
    const std::map<std::string, Json> &methods, std::vector<TypedRow> &responses,
    const int minimum_points)
{
    std::vector<TypedRow> models;
    std::vector<TypedRow> points;
    for (const auto &[target_id, method] : methods)
    {
        if (detail::text_value(method, "role") != "analyte") continue;
        auto fit = detail::fit_target(target_id, method, responses, minimum_points);
        models.push_back(std::move(fit.model));
        for (auto &point : fit.points)
            points.push_back(std::move(point));
    }
    return {models, points};
}

void quantify_samples(const std::map<std::string, Json> &methods,
                      std::vector<TypedRow> &responses, const std::vector<TypedRow> &models,
                      const bool require_qualifier, const double max_qc_error,
                      const double blank_max_response, const double carryover_max_response)
{
    std::map<std::string, const TypedRow *> model_by_target;
    for (const auto &model : models) model_by_target[row_text(model, calibration_model_columns, "target_id")] = &model;
    std::map<std::string, double> previous_response_by_target;
    for (auto &row : responses)
    {
        if (row_text(row, quantification_columns, "role") != "analyte") continue;
        const auto target_id = row_text(row, quantification_columns, "target_id");
        const auto method_it = methods.find(target_id);
        if (method_it == methods.end()) continue;
        const auto &method = method_it->second;
        const auto sample_type = row_text(row, quantification_columns, "sample_type");
        const auto peak_rt = row_number(row, quantification_columns, "peak_rt");
        const auto method_rt = number_value(method, "rt");
        if (std::isfinite(peak_rt) && std::isfinite(method_rt))
            set_cell(row, quantification_columns, "rt_error", peak_rt - method_rt);
        std::vector<std::string> flags;
        const auto normalized_response = text_value(method, "normalization") == "internal_standard"
            ? row_number(row, quantification_columns, "response_ratio")
            : row_number(row, quantification_columns, "response");
        if (sample_type == "blank" && std::isfinite(normalized_response))
        {
            if (std::isfinite(blank_max_response))
            {
                const auto blank_pass = normalized_response <= blank_max_response;
                set_cell(row, quantification_columns, "blank_status", blank_pass ? std::string("pass") : std::string("failed"));
                if (!blank_pass) flags.push_back("blank_response_above_limit");
            }
            if (std::isfinite(carryover_max_response))
            {
                const auto previous = previous_response_by_target.find(target_id);
                const auto carryover_pass = previous == previous_response_by_target.end() || normalized_response <= carryover_max_response;
                set_cell(row, quantification_columns, "carryover_status", carryover_pass ? std::string("pass") : std::string("failed"));
                if (!carryover_pass) flags.push_back("carryover_above_limit");
            }
        }
        else if (sample_type != "blank" && std::isfinite(normalized_response) &&
                 row_text(row, quantification_columns, "quantifier_status") == "matched")
            previous_response_by_target[target_id] = normalized_response;
        if (!std::isfinite(blank_max_response) && sample_type == "blank")
            set_cell(row, quantification_columns, "blank_status", std::string("not_evaluated"));
        if (!std::isfinite(carryover_max_response) && sample_type == "blank")
            set_cell(row, quantification_columns, "carryover_status", std::string("not_evaluated"));
        const auto qualifier_status = row_text(row, quantification_columns, "qualifier_status");
        if (qualifier_status == "pass") set_cell(row, quantification_columns, "qualifier_ratio_pass", true);
        else if (qualifier_status != "not_configured" && qualifier_status != "matched" && !qualifier_status.empty()) {
            set_cell(row, quantification_columns, "qualifier_ratio_pass", false);
            flags.push_back("qualifier_" + qualifier_status);
        }
        const auto model_it = model_by_target.find(target_id);
        if (row_text(row, quantification_columns, "status") == "matched" && model_it != model_by_target.end() &&
            row_text(*model_it->second, calibration_model_columns, "fit_status") == "ok")
        {
            const auto &model = *model_it->second;
            const auto y = text_value(method, "normalization") == "internal_standard"
                ? row_number(row, quantification_columns, "response_ratio") : row_number(row, quantification_columns, "response");
            const auto slope = row_number(model, calibration_model_columns, "coefficient_1");
            const auto intercept = row_number(model, calibration_model_columns, "coefficient_0");
            const auto model_name = row_text(model, calibration_model_columns, "model");
            calibration::InverseResult inverse;
            if (model_name == "quadratic")
            {
                calibration::QuadraticFit quadratic_fit;
                quadratic_fit.coefficient_0 = intercept;
                quadratic_fit.coefficient_1 = slope;
                quadratic_fit.coefficient_2 = row_number(model, calibration_model_columns, "coefficient_2");
                quadratic_fit.range_min = row_number(model, calibration_model_columns, "range_min");
                quadratic_fit.range_max = row_number(model, calibration_model_columns, "range_max");
                quadratic_fit.monotonicity_status = row_text(model, calibration_model_columns, "monotonicity_status");
                quadratic_fit.status = "ok";
                inverse = calibration::inverse_quadratic(quadratic_fit, y);
            }
            else if (model_name == "wagner")
            {
                calibration::WagnerFit wagner_fit;
                wagner_fit.coefficient_0 = intercept;
                wagner_fit.coefficient_1 = slope;
                wagner_fit.coefficient_2 = row_number(model, calibration_model_columns, "coefficient_2");
                wagner_fit.range_min = row_number(model, calibration_model_columns, "range_min");
                wagner_fit.range_max = row_number(model, calibration_model_columns, "range_max");
                wagner_fit.monotonicity_status = row_text(model, calibration_model_columns, "monotonicity_status");
                wagner_fit.plugin_status = "positive_plugin";
                wagner_fit.status = "ok";
                inverse = calibration::inverse_wagner(wagner_fit, y);
            }
            else if (model_name == "power")
            {
                calibration::PowerFit power_fit;
                power_fit.coefficient_0 = intercept;
                power_fit.coefficient_1 = slope;
                power_fit.range_min = row_number(model, calibration_model_columns, "range_min");
                power_fit.range_max = row_number(model, calibration_model_columns, "range_max");
                power_fit.monotonicity_status = row_text(model, calibration_model_columns, "monotonicity_status");
                power_fit.status = "ok";
                inverse = calibration::inverse_power(power_fit, y);
            }
            else if (model_name == "hill")
            {
                calibration::HillFit hill_fit;
                hill_fit.coefficient_0 = intercept;
                hill_fit.coefficient_1 = slope;
                hill_fit.coefficient_2 = row_number(model, calibration_model_columns, "coefficient_2");
                hill_fit.coefficient_3 = row_number(model, calibration_model_columns, "coefficient_3");
                hill_fit.range_min = row_number(model, calibration_model_columns, "range_min");
                hill_fit.range_max = row_number(model, calibration_model_columns, "range_max");
                hill_fit.monotonicity_status = row_text(model, calibration_model_columns, "monotonicity_status");
                hill_fit.status = "ok";
                inverse = calibration::inverse_hill(hill_fit, y);
            }
            else
            {
                calibration::LinearFit linear_fit;
                linear_fit.intercept = intercept;
                linear_fit.slope = slope;
                linear_fit.range_min = row_number(model, calibration_model_columns, "range_min");
                linear_fit.range_max = row_number(model, calibration_model_columns, "range_max");
                linear_fit.status = "ok";
                inverse = calibration::inverse_linear(linear_fit, y);
            }
            if (inverse.status == "invalid_response")
            {
                set_cell(row, quantification_columns, "status", std::string("invalid_response"));
                set_cell(row, quantification_columns, "calibration_range_status", std::string("invalid_response"));
                flags.push_back("invalid_response");
            }
            else
            {
                const auto is_concentration = text_value(method, "normalization") == "internal_standard"
                    ? row_number(row, quantification_columns, "internal_standard_concentration") : 1.0;
                if (!std::isfinite(is_concentration) || is_concentration <= 0.0)
                {
                    set_cell(row, quantification_columns, "internal_standard_status", std::string("invalid_concentration"));
                    set_cell(row, quantification_columns, "status", std::string("internal_standard_invalid_concentration"));
                    flags.push_back("invalid_internal_standard_concentration");
                    continue;
                }
                const auto calculated = inverse.concentration * is_concentration;
                const auto dilution = row_number(row, quantification_columns, "dilution_factor", 1.0);
                if (!std::isfinite(dilution) || dilution <= 0.0)
                {
                    set_cell(row, quantification_columns, "dilution_status", std::string("invalid"));
                    flags.push_back("invalid_dilution_factor");
                }
                else
                    set_cell(row, quantification_columns, "dilution_status", dilution == 1.0 ? std::string("not_applied") : std::string("applied"));
                const auto final_value = calculated * dilution;
                set_cell(row, quantification_columns, "calculated_concentration", calculated);
                set_cell(row, quantification_columns, "final_concentration", final_value);
                std::string status = inverse.status;
                set_cell(row, quantification_columns, "calibration_range_status",
                         status == "ok" ? std::string("in_range") : status);
                if (status != "ok") flags.push_back(status);
                else if (require_qualifier && std::holds_alternative<bool>(get_cell(row, quantification_columns, "qualifier_ratio_pass")) &&
                         !row_boolean(row, quantification_columns, "qualifier_ratio_pass")) { status = "qualifier_failed"; flags.push_back(status); }
                const auto nominal = row_number(row, quantification_columns, "nominal_concentration");
                if (std::isfinite(nominal) && nominal != 0.0) {
                    const auto accuracy = 100.0 * final_value / nominal;
                    set_cell(row, quantification_columns, "accuracy_percent", accuracy);
                    if (sample_type == "qc") {
                        const auto qc_pass = std::abs(accuracy - 100.0) <= max_qc_error;
                        set_cell(row, quantification_columns, "qc_status", qc_pass ? std::string("pass") : std::string("failed"));
                        if (!qc_pass) {
                            flags.push_back("qc_accuracy_out_of_range"); status = "qc_failed";
                        }
                    }
                }
                set_cell(row, quantification_columns, "status", std::move(status));
            }
        }
        else if (model_it == model_by_target.end() || row_text(*model_it->second, calibration_model_columns, "fit_status") != "ok")
        {
            set_cell(row, quantification_columns, "status", std::string("calibration_not_available"));
            flags.push_back("calibration_not_available");
        }
        if (!flags.empty())
        {
            std::ostringstream joined;
            for (std::size_t i = 0; i < flags.size(); ++i) { if (i != 0) joined << ','; joined << flags[i]; }
            set_cell(row, quantification_columns, "flags", joined.str());
        }
    }
}
}

static void attach_calibration_points(std::vector<detail::TypedRow> &responses,
                                      const std::vector<detail::TypedRow> &points)
{
    using namespace detail;
    std::map<std::pair<std::string, std::string>, std::size_t> response_by_key;
    for (std::size_t index = 0; index < responses.size(); ++index)
        response_by_key[{row_text(responses[index], quantification_columns, "analysis"),
                         row_text(responses[index], quantification_columns, "target_id")}] = index;
    for (const auto &point : points) {
        const auto key = std::make_pair(row_text(point, calibration_point_columns, "analysis"),
                                        row_text(point, calibration_point_columns, "target_id"));
        const auto found = response_by_key.find(key);
        if (found == response_by_key.end()) continue;
        auto &response = responses[found->second];
        for (const auto *field : {"regression_concentration", "included", "back_calculated_concentration",
                                  "residual", "relative_residual", "exclusion_reason"})
            set_cell(response, quantification_columns, field, get_cell(point, calibration_point_columns, field));
    }
}

static void apply_models(const std::map<std::string, Json> &methods,
                         std::vector<detail::TypedRow> &responses,
                         const std::vector<detail::TypedRow> &models, const Json &parameters)
{
    const auto threshold = [&](const char *key) {
        const auto it = parameters.find(key);
        return it != parameters.end() && it->is_number() && it->get<double>() >= 0.0
            ? it->get<double>() : std::numeric_limits<double>::quiet_NaN();
    };
    detail::quantify_samples(methods, responses, models, parameters.value("require_qualifier", false),
                             parameters.value("qc_max_relative_error", 20.0),
                             threshold("blank_max_response"), threshold("carryover_max_response"));
}

class CalibrationDigest {
public:
    void append(std::string_view bytes) {
        for (const auto byte : bytes) {
            hash_ ^= static_cast<unsigned char>(byte);
            hash_ *= 1099511628211ULL;
        }
    }

    std::string text() const {
        std::ostringstream result;
        result << "fnv1a64:" << std::hex << std::setfill('0') << std::setw(16) << hash_;
        return result.str();
    }

private:
    std::uint64_t hash_ = 14695981039346656037ULL;
};

static std::string mrm_method_signature(Json method, double tolerance)
{
    std::sort(method.begin(), method.end(), [](const Json &a, const Json &b) {
        return a.at("target_id") < b.at("target_id");
    });
    CalibrationDigest digest;
    digest.append(Json{{"signature_version", 1}, {"transition_tolerance_ppm", tolerance},
                       {"targets", std::move(method)}}.dump());
    return digest.text();
}

static Json mrm_control_rows(sdk::PluginProjectAccess &, const Json &,
                            const char *, const std::vector<std::string> &);
static Json normalize_mrm_method(Json rows, double tolerance);

Json quantify(sdk::PluginProjectAccess &access, const Json &parameters)
{
    std::string stage = "response extraction";
    try
    {
        std::vector<Json> method_rows;
        const auto method = normalize_mrm_method(
            mrm_control_rows(access, parameters, "mrm_quantification_method", detail::quantification_method_columns),
            parameters.value("transition_tolerance_ppm", 20.0));
        auto assignments = mrm_control_rows(access, parameters, "quant_sample_assignments",
            {"analysis", "target_id", "sample_type", "calibration_level", "nominal_concentration", "dilution_factor", "exclude"});
        detail::reject(utils::validate_assignments(assignments));
        auto responses = extract_response_rows(access, parameters, &method_rows, &method, &assignments);
        stage = "building enabled method index";
        const auto methods = detail::enabled_methods(method_rows);
        stage = "reading quantification parameters";
        const auto minimum_points = parameters.value("minimum_calibration_points", 3);
        stage = "fitting calibration models";
        access.report_progress(0.92, "Fitting quantification calibration models");
        const auto calibration = detail::fit_quantification_calibration(methods, responses, minimum_points);
        const auto &models = calibration.first;
        const auto &points = calibration.second;
        attach_calibration_points(responses, points);
        stage = "publishing calibration models";
        detail::emit_typed_rows(access, "quantification_calibration_models_result",
                                detail::calibration_model_columns, detail::calibration_model_types, models);
        stage = "quantifying samples";
        access.report_progress(0.96, "Applying calibration models to samples");
        apply_models(methods, responses, models, parameters);
        stage = "publishing quantification table";
        detail::emit_typed_rows(access, "quantification_result", detail::quantification_columns,
                                detail::quantification_types, responses);
        detail::emit_mrm_method_rows(access, Json(method_rows));
        access.report_progress(1.0, "Quantification workflow completed");
        return Json{{"status", "finished"}, {"responses", responses.size()}, {"models", models.size()},
                    {"points", points.size()}, {"results", responses.size()}, {"rows", responses.size()}};
    }
    catch (const std::exception &error)
    {
        throw std::invalid_argument("mass_spec.chromatograms.mrm_calibration_and_quantification at " + stage + ": " + error.what());
    }
}

static Json normalize_mrm_method(Json rows, double tolerance)
{
    if (!rows.is_array() || rows.empty())
        throw std::invalid_argument("MRM calibration requires at least one method target.");
    const std::map<std::string, Json> method_defaults{
        {"enabled", true}, {"regression_model", "linear"}, {"weighting", "none"},
        {"intercept_mode", "free"}, {"replicate_mode", "individual"}};
    const std::vector<std::string> real_columns{
        "rt", "rt_tolerance", "quantifier_precursor_mz", "quantifier_product_mz",
        "quantifier_mz_tolerance_ppm", "qualifier_precursor_mz", "qualifier_product_mz",
        "qualifier_mz_tolerance_ppm", "expected_ratio", "ratio_tolerance"};
    for (auto &row : rows) {
        if (!row.is_object()) throw std::invalid_argument("MRM method rows must be objects.");
        for (auto it = row.begin(); it != row.end();) {
            const auto known_column = std::find(detail::quantification_method_columns.begin(),
                                                detail::quantification_method_columns.end(), it.key());
            if (it->is_null() || (known_column == detail::quantification_method_columns.end() && it.key() != "mrm_only"))
                it = row.erase(it);
            else ++it;
        }
        row["mrm_only"] = true;
        for (const auto &column : real_columns) {
            const auto value = row.find(column);
            if (value != row.end() && value->is_number())
                *value = value->get<double>();
        }
        if (!row.contains("quantifier_mz_tolerance_ppm")) row["quantifier_mz_tolerance_ppm"] = tolerance;
        if (row.contains("qualifier_precursor_mz") || row.contains("qualifier_product_mz")) {
            if (!row.contains("qualifier_mz_tolerance_ppm")) row["qualifier_mz_tolerance_ppm"] = tolerance;
        }
        row["normalization"] = detail::text_value(row, "internal_standard_id").empty() ? "none" : "internal_standard";
        if (!row.contains("response_metric")) row["response_metric"] = "area";
        for (const auto &[field, value] : method_defaults)
            if (!row.contains(field)) row[field] = value;
        if (row.value("role", std::string{}) == "internal_standard") {
            row["regression_model"] = nullptr;
            row["weighting"] = nullptr;
            row["intercept_mode"] = nullptr;
            row["replicate_mode"] = nullptr;
        }
    }
    detail::reject(utils::validate_method(rows));
    return rows;
}

static Json mrm_control_rows(sdk::PluginProjectAccess &access, const Json &parameters,
                            const char *name, const std::vector<std::string> &columns)
{
    const auto &value = parameters.at(name);
    if (!value.is_object() || !value.contains("$result_ref")) return value;
    return base::utils::read_control_rows(access, parameters, (std::string{"parameter:"} + name).c_str(), columns);
}

static Json mrm_assignments(sdk::PluginProjectAccess &access, const Json &parameters, bool calibration)
{
    auto assignments = mrm_control_rows(access, parameters, "quant_sample_assignments",
        {"analysis", "target_id", "sample_type", "calibration_level", "nominal_concentration", "dilution_factor", "exclude"});
    if (assignments.is_array())
        for (auto &row : assignments) {
            if (!row.is_object()) continue;
            for (auto it = row.begin(); it != row.end();) {
                if (it->is_null()) it = row.erase(it);
                else ++it;
            }
        }
    detail::reject(utils::validate_assignments(assignments));
    for (const auto &row : assignments) {
        const auto role = row.at("sample_type").get<std::string>();
        if ((calibration && role == "unknown") || (!calibration && role == "calibrator"))
            throw std::invalid_argument("Analysis role " + role + " is invalid for this MRM operation.");
    }
    return assignments;
}

Json mrm_calibration(sdk::PluginProjectAccess &access, const Json &parameters)
{
    using namespace detail;
    const auto tolerance = parameters.value("transition_tolerance_ppm", 20.0);
    auto method = normalize_mrm_method(
        mrm_control_rows(access, parameters, "mrm_quantification_method", quantification_method_columns), tolerance);
    const auto signature = mrm_method_signature(method, tolerance);
    auto assignments = mrm_assignments(access, parameters, true);
    const auto methods = enabled_methods(method.get<std::vector<Json>>());
    auto responses = extract_response_rows(access, parameters, nullptr, &method, &assignments);
    auto [models, points] = fit_quantification_calibration(methods, responses,
                                                           parameters.value("minimum_calibration_points", 3));
    if (models.empty()) throw std::invalid_argument("MRM calibration requires an enabled analyte.");
    if (responses.empty()) throw std::invalid_argument("MRM calibration requires assigned reference analyses.");
    attach_calibration_points(responses, points);
    apply_models(methods, responses, models, parameters);
    if (parameters.value("require_calibration_qc", false)) {
        for (auto &model : models) {
            const auto target = row_text(model, calibration_model_columns, "target_id");
            bool evaluated = false;
            bool passed = true;
            for (const auto &row : responses) {
                if (row_text(row, quantification_columns, "target_id") != target ||
                    row_text(row, quantification_columns, "sample_type") != "qc") continue;
                evaluated = true;
                passed = passed && row_text(row, quantification_columns, "qc_status") == "pass";
            }
            if (row_text(model, calibration_model_columns, "calibration_acceptance_status") == "accepted" &&
                (!evaluated || !passed))
                set_cell(model, calibration_model_columns, "calibration_acceptance_status",
                         std::string(evaluated ? "qc_failed" : "qc_missing"));
        }
    }

    std::random_device random;
    std::ostringstream identity;
    for (int i = 0; i < 4; ++i) identity << std::hex << random() << '-';
    const auto calibration_id = identity.str();
    std::vector<TypedRow> model_rows;
    model_rows.reserve(models.size());
    for (const auto &model : models) {
        TypedRow row;
        row.reserve(mrm_calibration_models_columns.size());
        row.emplace_back(calibration_id);
        row.emplace_back(signature);
        row.emplace_back(tolerance);
        row.insert(row.end(), model.begin(), model.end());
        model_rows.push_back(std::move(row));
    }
    for (auto &row : responses) row.emplace_back(calibration_id);
    emit_typed_rows(access, "calibration_result", mrm_calibration_columns, mrm_calibration_types, responses);
    emit_typed_rows(access, "calibration_models_result", mrm_calibration_models_columns,
                    mrm_calibration_models_types, model_rows);
    emit_mrm_method_rows(access, method);
    return {{"status", "finished"}, {"calibration_id", calibration_id},
            {"models", models.size()}, {"reference_rows", responses.size()}};
}

Json mrm_quantification(sdk::PluginProjectAccess &access, const Json &parameters)
{
    using namespace detail;
    const auto observations = base::utils::read_control_rows(access, parameters, "calibration_result", mrm_calibration_columns);
    const auto stored_models = base::utils::read_control_rows(access, parameters, "calibration_models_result", mrm_calibration_models_columns);
    const auto method_rows = base::utils::read_control_rows(access, parameters, "mrm_quantification_method_result",
                                                             quantification_method_columns);
    if (observations.empty()) throw std::invalid_argument("The MRM calibration observations table is empty.");
    if (stored_models.empty()) throw std::invalid_argument("The MRM calibration models table is empty.");
    if (method_rows.empty()) throw std::invalid_argument("The MRM quantification method table is empty.");
    const auto calibration_id = stored_models.front().at("calibration_id").get<std::string>();
    if (calibration_id.empty()) throw std::invalid_argument("The MRM calibration ID is missing.");
    Json method = Json::array();
    for (const auto &row : method_rows) method.push_back(row);
    const auto tolerance = stored_models.front().at("transition_tolerance_ppm").get<double>();
    method = normalize_mrm_method(std::move(method), tolerance);
    const auto signature = mrm_method_signature(method, tolerance);
    const auto methods = enabled_methods(method.get<std::vector<Json>>());
    std::set<std::string> model_targets;
    std::vector<TypedRow> models;
    std::map<std::string, Json> model_rows_by_target;
    for (const auto &row : stored_models) {
        const auto target = row.at("target_id").get<std::string>();
        if (row.at("calibration_id") != calibration_id)
            throw std::invalid_argument("Calibration model rows contain inconsistent calibration IDs.");
        if (row.at("method_signature") != signature || row.at("transition_tolerance_ppm") != tolerance)
            throw std::invalid_argument("The MRM method does not match the method used to fit this calibration.");
        if (!methods.contains(target)) throw std::invalid_argument("Unknown target in calibration table: " + target);
        Json model_fields = Json::object();
        for (const auto &column : calibration_model_columns)
            model_fields[column] = row.value(column, Json{});
        const auto [it, inserted] = model_rows_by_target.emplace(target, model_fields);
        (void)it;
        if (!inserted)
            throw std::invalid_argument("Calibration models table contains more than one row for target " + target);
    }
    for (const auto &row : observations) {
        if (row.at("calibration_id") != calibration_id)
            throw std::invalid_argument("Calibration observations and models have different calibration IDs.");
        const auto target = row.at("target_id").get<std::string>();
        if (!methods.contains(target)) throw std::invalid_argument("Unknown target in calibration observations: " + target);
    }
    for (const auto &[target, row] : model_rows_by_target) {
        if (!model_targets.insert(target).second)
            throw std::invalid_argument("Duplicate calibration model for target " + target);
        if (row.at("fit_status") != "ok" || row.at("calibration_acceptance_status") != "accepted") continue;
        TypedRow model;
        model.push_back(target);
        for (std::size_t i = 0; i < calibration_model_columns.size(); ++i)
            if (calibration_model_columns[i] != "target_id")
                model.push_back(config_cell(row, calibration_model_columns[i], calibration_model_types[i], nullptr));
        models.push_back(std::move(model));
    }
    if (model_rows_by_target.empty()) throw std::invalid_argument("Calibration models table contains no target rows.");
    auto assignments = mrm_assignments(access, parameters, false);
    auto responses = extract_response_rows(access, parameters, nullptr, &method, &assignments);
    apply_models(methods, responses, models, parameters);
    emit_typed_rows(access, "quantification_result", quantification_columns, quantification_types, responses);
    return {{"status", "finished"}, {"calibration_id", calibration_id}, {"rows", responses.size()}};
}

static void check_arrow(const arrow::Status &status)
{
    if (!status.ok()) throw std::runtime_error(status.ToString());
}

template<typename T>
static T calibration_arrow_value(arrow::Result<T> result)
{
    check_arrow(result.status());
    return std::move(result).ValueOrDie();
}

static constexpr std::array calibration_files{
    std::pair{"calibration_result", "calibration.arrow"},
    std::pair{"calibration_models_result", "calibration-models.arrow"},
    std::pair{"mrm_quantification_method_result", "quantification-method.arrow"}
};

static const std::vector<std::string> &calibration_file_columns(const std::string &port)
{
    if (port == "calibration_result") return detail::mrm_calibration_columns;
    if (port == "calibration_models_result") return detail::mrm_calibration_models_columns;
    return detail::quantification_method_columns;
}

static std::string calibration_file_identity(const std::shared_ptr<arrow::RecordBatch> &batch,
                                             std::string identity)
{
    const auto column = batch->GetColumnByName("calibration_id");
    if (!column || column->type_id() != arrow::Type::STRING)
        throw std::invalid_argument("Calibration file has no string calibration_id column.");
    const auto &values = static_cast<const arrow::StringArray &>(*column);
    for (std::int64_t row = 0; row < values.length(); ++row) {
        if (values.IsNull(row) || values.GetView(row).empty())
            throw std::invalid_argument("Calibration file has a missing calibration ID.");
        if (identity.empty()) identity = values.GetString(row);
        if (values.GetView(row) != identity)
            throw std::invalid_argument("Calibration rows contain different IDs.");
    }
    return identity;
}

static std::string calibration_file_digest(sdk::PluginProjectAccess &access,
                                           const std::filesystem::path &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read calibration file: " + path.filename().string());
    CalibrationDigest digest;
    std::array<char, 65536> buffer;
    while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
        if (access.is_cancelled()) throw std::runtime_error("Calibration transfer cancelled.");
        digest.append(std::string_view(buffer.data(), static_cast<std::size_t>(input.gcount())));
    }
    if (input.bad() || !input.eof()) throw std::runtime_error("Cannot hash calibration file: " + path.filename().string());
    return digest.text();
}

Json save_mrm_calibration(sdk::PluginProjectAccess &access, const Json &parameters)
{
    using namespace detail;
    const auto directory_argument = parameters.at("calibration_directory").get<std::string>();
    if (directory_argument.empty()) throw std::invalid_argument("Choose a calibration directory.");
    const auto directory = std::filesystem::u8path(directory_argument);
    const auto models = base::utils::read_control_rows(access, parameters, "calibration_models_result",
                                                       mrm_calibration_models_columns);
    if (models.empty()) throw std::invalid_argument("Cannot save empty calibration models.");
    const auto tolerance = models.front().at("transition_tolerance_ppm").get<double>();
    const auto method = normalize_mrm_method(base::utils::read_control_rows(
        access, parameters, "mrm_quantification_method_result", quantification_method_columns, "target_id"), tolerance);
    const auto signature = mrm_method_signature(method, tolerance);
    for (const auto &model : models)
        if (model.at("method_signature") != signature || model.at("transition_tolerance_ppm") != tolerance)
            throw std::invalid_argument("Cannot save a method that differs from the fitted calibration.");
    if (!std::filesystem::create_directory(directory))
        throw std::invalid_argument("The calibration folder already exists.");
    std::string identity;
    const auto manifest_path = directory / "manifest.json";
    Json files = Json::object();
    try {
        for (const auto &[port, file] : calibration_files) {
            const auto &columns = calibration_file_columns(port);
            const auto path = (directory / file).u8string();
            auto sink = calibration_arrow_value(arrow::io::FileOutputStream::Open(
                std::string(path.begin(), path.end())));
            std::shared_ptr<arrow::ipc::RecordBatchWriter> writer;
            bool nonempty = false;
            access.read_typed_batches(base::utils::input_table(parameters, port), columns,
                [&](const sdk::PluginProjectAccess::BatchView &batch) {
                    if (access.is_cancelled()) throw std::runtime_error("Calibration save cancelled.");
                    if (port != "mrm_quantification_method_result")
                        identity = calibration_file_identity(batch.record_batch(), std::move(identity));
                    nonempty = nonempty || batch.row_count() > 0;
                    if (!writer) writer = calibration_arrow_value(arrow::ipc::MakeFileWriter(sink, batch.record_batch()->schema()));
                    check_arrow(writer->WriteRecordBatch(*batch.record_batch()));
                });
            if (!writer || !nonempty) throw std::invalid_argument("Cannot save an empty calibration table.");
            check_arrow(writer->Close());
            check_arrow(sink->Close());
            files[file] = calibration_file_digest(access, directory / file);
        }
        std::ofstream manifest(manifest_path, std::ios::binary);
        manifest << Json{{"version", 1}, {"calibration_id", identity}, {"method_signature", signature},
                         {"files", std::move(files)}}.dump(2) << '\n';
        manifest.close();
        if (!manifest) throw std::runtime_error("Cannot write the calibration manifest.");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(manifest_path, ignored);
        for (const auto &[port, file] : calibration_files) {
            (void)port;
            std::filesystem::remove(directory / file, ignored);
        }
        std::filesystem::remove(directory, ignored);
        throw;
    }
    return {{"status", "finished"}, {"calibration_id", identity}};
}

Json load_mrm_calibration(sdk::PluginProjectAccess &access, const Json &parameters)
{
    const auto directory_argument = parameters.at("calibration_directory").get<std::string>();
    if (directory_argument.empty()) throw std::invalid_argument("Choose a calibration directory.");
    const auto directory = std::filesystem::u8path(directory_argument);
    std::ifstream manifest_input(directory / "manifest.json", std::ios::binary);
    if (!manifest_input) throw std::invalid_argument("Calibration bundle is missing manifest.json.");
    const auto manifest = Json::parse(manifest_input);
    if (manifest.value("version", 0) != 1)
        throw std::invalid_argument("Unsupported calibration bundle version.");
    const auto expected_id = manifest.at("calibration_id").get<std::string>();
    const auto signature = manifest.at("method_signature").get<std::string>();
    const auto &files = manifest.at("files");
    if (expected_id.empty() || signature.empty() || !files.is_object() || files.size() != calibration_files.size())
        throw std::invalid_argument("Calibration bundle manifest is incomplete.");
    for (const auto &[port, file] : calibration_files) {
        (void)port;
        if (!files.contains(file) || calibration_file_digest(access, directory / file) != files.at(file).get<std::string>())
            throw std::invalid_argument(std::string("Calibration file checksum does not match: ") + file);
    }
    std::vector<std::shared_ptr<arrow::ipc::RecordBatchFileReader>> readers;
    std::string identity;
    for (const auto &[port, file] : calibration_files) {
        const auto path = (directory / file).u8string();
        auto source = calibration_arrow_value(arrow::io::ReadableFile::Open(std::string(path.begin(), path.end())));
        auto reader = calibration_arrow_value(arrow::ipc::RecordBatchFileReader::Open(std::move(source)));
        bool nonempty = false;
        for (int i = 0; i < reader->num_record_batches(); ++i) {
            if (access.is_cancelled()) throw std::runtime_error("Calibration load cancelled.");
            auto batch = calibration_arrow_value(reader->ReadRecordBatch(i));
            if (port != "mrm_quantification_method_result")
                identity = calibration_file_identity(batch, std::move(identity));
            if (std::string_view(port) == "calibration_models_result") {
                const auto column = batch->GetColumnByName("method_signature");
                if (!column || column->type_id() != arrow::Type::STRING)
                    throw std::invalid_argument("Calibration models are missing the method signature.");
                const auto &values = static_cast<const arrow::StringArray &>(*column);
                for (std::int64_t row = 0; row < values.length(); ++row)
                    if (values.IsNull(row) || values.GetView(row) != signature)
                        throw std::invalid_argument("Calibration model signature does not match its manifest.");
            }
            nonempty = nonempty || batch->num_rows() > 0;
        }
        if (!nonempty) throw std::invalid_argument(std::string(port) + " is empty.");
        readers.push_back(std::move(reader));
    }
    if (identity != expected_id)
        throw std::invalid_argument("Calibration bundle ID does not match its manifest.");
    for (std::size_t table = 0; table < readers.size(); ++table) {
        const auto &reader = readers[table];
        for (int i = 0; i < reader->num_record_batches(); ++i) {
            if (access.is_cancelled()) throw std::runtime_error("Calibration load cancelled.");
            access.emit_table_batch(calibration_files[table].first, calibration_arrow_value(reader->ReadRecordBatch(i)));
        }
    }
    return {{"status", "finished"}, {"calibration_id", identity}};
}
}
