#include "streamfind/catalogue.hpp"
#include "streamfind/core_operations.hpp"
#include "streamfind/operation_execution_context.hpp"
#include "streamfind/project.hpp"

#include <arrow/api.h>

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace streamfind::workflow_logic_contract_detail {

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

class CapturingOutput final : public OperationOutputSink {
public:
    Json begin(const Json &value) override {
        descriptor = value;
        bytes.clear();
        table_rows = Json::array();
        next_table_sequence = 0;
        return {{"output_handle", "logic-output"}};
    }

    void write(const std::string &handle, std::uint64_t sequence,
               const std::vector<unsigned char> &value) override {
        require(handle == "logic-output", "logic operation used an unknown output handle");
        require(sequence == 0, "scalar logic result used an unexpected output sequence");
        bytes = value;
        if (descriptor.contains("output_port")) port_bytes[descriptor.at("output_port").get<std::string>()] = value;
    }

    Json finish(const std::string &handle, const Json &) override {
        require(handle == "logic-output", "logic operation finished an unknown output handle");
        return {{"result_id", "logic-result"}};
    }

    void abort(const std::string &, const std::string &reason) override {
        abort_reason = reason;
    }

    void write_table_batch(const std::string &handle, std::uint64_t sequence,
                           const std::shared_ptr<arrow::RecordBatch> &batch) override {
        require(handle == "logic-output", "CSV reader used an unknown output handle");
        require(sequence == next_table_sequence++, "CSV reader wrote batches out of order");
        require(batch != nullptr, "CSV reader wrote an empty batch handle");
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            Json values = Json::array();
            for (int column = 0; column < batch->num_columns(); ++column) {
                const auto scalar_result = batch->column(column)->GetScalar(row);
                require(scalar_result.ok(), "CSV reader produced an unreadable Arrow scalar");
                const auto &scalar = *scalar_result;
                if (!scalar->is_valid) {
                    values.push_back(nullptr);
                } else if (const auto value = std::dynamic_pointer_cast<arrow::StringScalar>(scalar)) {
                    values.push_back(std::string(value->view()));
                } else if (const auto value = std::dynamic_pointer_cast<arrow::BooleanScalar>(scalar)) {
                    values.push_back(value->value);
                } else if (const auto value = std::dynamic_pointer_cast<arrow::Int64Scalar>(scalar)) {
                    values.push_back(value->value);
                } else if (const auto value = std::dynamic_pointer_cast<arrow::DoubleScalar>(scalar)) {
                    values.push_back(value->value);
                } else {
                    values.push_back(scalar->ToString());
                }
            }
            table_rows.push_back(std::move(values));
        }
    }

    Json descriptor = Json::object();
    std::vector<unsigned char> bytes;
    std::map<std::string, std::vector<unsigned char>> port_bytes;
    std::string abort_reason;
    Json table_rows = Json::array();
    std::uint64_t next_table_sequence{0};
};

class Context final : public OperationExecutionContext {
public:
    std::string operation_instance() const override { return "workflow-logic-contract"; }
    int workflow_revision() const override { return 1; }
    void log(std::string_view) override {}
    Json resolve_inputs(const Json &inputs) override { return inputs; }
    Json request_data(const data_proxy::Envelope &) override {
        throw std::runtime_error("unexpected data-proxy request");
    }
    bool has_output_sink() const override { return true; }
    std::string computation_key() const override { return {}; }
    OperationOutputSink &outputs() override { return output; }
    void report_progress(double, std::string_view) override {}
    void report_event(std::string_view, const Json &) override {}
    bool cancellation_requested() const override { return false; }

    CapturingOutput output;
};

Json run(const OperationRegistry &operations, Context &context,
         const std::string &id, Json parameters, Json inputs = Json::object()) {
    const auto *operation = operations.find(id);
    require(operation != nullptr, "workflow logic operation was not registered");
    context.output.descriptor = Json::object();
    context.output.bytes.clear();
    context.output.port_bytes.clear();
    context.output.abort_reason.clear();
    const auto result = operation->run_context(context, parameters, id, inputs);
    require(!context.output.bytes.empty(), "workflow logic operation did not publish its JSON result");
    require(result.at("emitted_results").is_object() && !result.at("emitted_results").empty(),
            "workflow operation did not return its published result reference");
    return Json::parse(std::string(context.output.bytes.begin(), context.output.bytes.end()));
}

void write_utf16_le(const std::filesystem::path &path, std::string_view content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("could not create UTF-16 CSV fixture");
    const unsigned char bom[]{0xff, 0xfe};
    output.write(reinterpret_cast<const char *>(bom), 2);
    for (const auto character : content) {
        output.put(character);
        output.put('\0');
    }
    if (!output) throw std::runtime_error("could not write UTF-16 CSV fixture");
}

std::filesystem::path create_test_directory() {
    const auto root = std::filesystem::path(STREAMFIND_TEST_REPO_ROOT) / "tmp" / "projects";
    std::filesystem::create_directories(root);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto directory = root / ("workflow-logic-contract-" + std::to_string(stamp));
    std::filesystem::create_directories(directory);
    return directory;
}

void expect_failure(const OperationRegistry &operations, Context &context,
                    const std::string &id, Json parameters, std::string_view message,
                    Json inputs = Json::object()) {
    bool rejected = false;
    std::string actual_message = "operation completed successfully";
    try {
        static_cast<void>(run(operations, context, id, std::move(parameters), std::move(inputs)));
    } catch (const std::exception &error) {
        actual_message = error.what();
        rejected = std::string_view(error.what()).find(message) != std::string_view::npos;
    }
    if (!rejected)
        throw std::runtime_error("operation " + id + " expected diagnostic containing '" +
                                 std::string(message) + "', got '" + actual_message + "'");
}

void verify_boolean_and_comparison(const OperationRegistry &operations, Context &context) {
    require(run(operations, context, "streamfind.operators.boolean_and",
               Json::object(), {{"values", {true, true, true}}}) == true,
            "Boolean AND returned the wrong result");
    require(run(operations, context, "streamfind.operators.boolean_or",
               Json::object(), {{"values", {false, true, false}}}) == true,
            "Boolean OR returned the wrong result");
    require(run(operations, context, "streamfind.operators.boolean_and", Json::object(),
                {{"values", {{{"result_id", "bool-true"}, {"payload", true}},
                             {{"result_id", "bool-true-2"}, {"payload", true}}}}}) == true,
            "Boolean AND did not unwrap connected Boolean result payloads");
    require(run(operations, context, "streamfind.operators.boolean_not", Json::object(),
                {{"value", false}}) == true,
            "Boolean NOT returned the wrong result");
    expect_failure(operations, context, "streamfind.operators.boolean_and", Json::object(),
                   "at least one connected input", {{"values", Json::array()}});
    expect_failure(operations, context, "streamfind.operators.boolean_or", Json::object(),
                   "must be a Boolean", {{"values", {true, 1}}});

    require(run(operations, context, "streamfind.operators.equal", Json::object(),
                {{"left", "sample"}, {"right", "sample"}}) == true,
            "ordinal string equality returned the wrong result");
    require(run(operations, context, "streamfind.operators.equal", Json::object(),
                {{"left", {{"result_id", "left-result"}, {"payload", "sample"}}},
                 {"right", "sample"}}) == true,
            "equality did not read a materialized scalar input artifact");
    require(run(operations, context, "streamfind.operators.equal", Json::object(),
                {{"left", 1}, {"right", 1.0}}) == true,
            "exact mixed numeric equality returned the wrong result");
    require(run(operations, context, "streamfind.operators.greater_than",
               Json::object(), {{"left", std::uint64_t{9007199254740993ULL}},
                                {"right", std::uint64_t{9007199254740992ULL}}}) == true,
            "integer comparison lost precision");
    expect_failure(operations, context, "streamfind.operators.less_than",
                   Json::object(), "lose integer precision",
                   {{"left", std::uint64_t{9007199254740993ULL}}, {"right", 9007199254740992.0}});
    expect_failure(operations, context, "streamfind.operators.equal", Json::object(),
                   "must not be null", {{"left", nullptr}, {"right", nullptr}});
    expect_failure(operations, context, "streamfind.operators.equal", Json::object(),
                   "Connect a data input");
}

void verify_numeric_predicates(const OperationRegistry &operations, Context &context) {
    require(run(operations, context, "streamfind.operators.approx_equal",
               {{"atol", 0.001}, {"rtol", 0.001}},
               {{"left", 100.0}, {"right", 100.05}}) == true,
            "approximate equality ignored its tolerance formula");
    require(run(operations, context, "streamfind.operators.approx_equal",
               Json::object(), {{"left", 100.0}, {"right", 101.0}}) == false,
            "zero-tolerance approximate equality accepted unequal values");
    require(run(operations, context, "streamfind.operators.approx_equal",
               Json::object(), {{"left", std::numeric_limits<double>::max()},
                                {"right", -std::numeric_limits<double>::max()}}) == false,
            "approximate equality overflowed for opposite extreme finite values");
    expect_failure(operations, context, "streamfind.operators.approx_equal",
                   {{"atol", -0.1}}, "finite and non-negative",
                   {{"left", 1.0}, {"right", 1.0}});

    require(run(operations, context, "streamfind.operators.in_range",
               Json::object(), {{"value", 0.0}, {"minimum", 0.0}, {"maximum", 1.0}}) == true,
            "inclusive range rejected its lower endpoint");
    require(run(operations, context, "streamfind.operators.in_range",
               {{"include_minimum", false}},
               {{"value", 0.0}, {"minimum", 0.0}, {"maximum", 1.0}}) == false,
            "exclusive range accepted its lower endpoint");
    expect_failure(operations, context, "streamfind.operators.in_range",
                   Json::object(), "must not exceed",
                   {{"value", 0.0}, {"minimum", 2.0}, {"maximum", 1.0}});

    require(run(operations, context, "streamfind.operators.is_null", Json::object(),
                {{"value", nullptr}}) == true,
            "is_null did not inspect explicit null data");
    require(run(operations, context, "streamfind.operators.is_finite", Json::object(),
                {{"value", 1.25}}) == true,
            "is_finite rejected a finite value");
    require(run(operations, context, "streamfind.operators.is_finite",
               Json::object(), {{"value", std::numeric_limits<double>::infinity()}}) == false,
            "is_finite accepted an infinite value");
}

void verify_selection_and_failures(const OperationRegistry &operations, Context &context) {
    require(run(operations, context, "streamfind.inputs.constant_value",
                {{"value", 42}}) == 42,
            "constant value did not publish its configured JSON value");
    require(run(operations, context, "streamfind.inputs.constant_value",
                {{"value", nullptr}}).is_null(),
            "constant value did not preserve an explicit null");
    require(run(operations, context, "streamfind.converters.scalar_to_string", Json::object(),
                {{"value", "semicolon;"}}) == "semicolon;",
            "scalar-to-string conversion changed a string value");
    require(run(operations, context, "streamfind.converters.scalar_to_string", Json::object(),
                {{"value", true}}) == "true",
            "scalar-to-string conversion did not use JSON Boolean spelling");
    require(run(operations, context, "streamfind.converters.scalar_to_string", Json::object(),
                {{"value", 12.5}}) == "12.5",
            "scalar-to-string conversion did not use JSON numeric spelling");
    expect_failure(operations, context, "streamfind.converters.scalar_to_string", Json::object(),
                   "objects and arrays", {{"value", {{"delimiter", ";"}}}});
    require(run(operations, context, "streamfind.converters.scalar_to_integer", Json::object(),
                {{"value", 12.0}}) == 12,
            "scalar-to-integer conversion rejected an integral number");
    expect_failure(operations, context, "streamfind.converters.scalar_to_integer", Json::object(),
                   "no fractional part", {{"value", 12.5}});
    require(run(operations, context, "streamfind.converters.integer_to_real", Json::object(),
                {{"value", 12}}) == 12.0,
            "integer-to-real conversion did not widen an exactly representable integer");
    require(run(operations, context, "streamfind.converters.json_to_real", Json::object(),
                {{"value", 12.5}}) == 12.5,
            "JSON-to-real conversion did not preserve a numeric value");
    expect_failure(operations, context, "streamfind.converters.json_to_real", Json::object(),
                   "must be a JSON number", {{"value", "12.5"}});
    require(!operations.find("streamfind.converters.scalar_to_real"),
            "generic value-to-real conversion must not be registered");
    require(run(operations, context, "streamfind.converters.scalar_to_boolean", Json::object(),
                {{"value", "false"}}) == false,
            "scalar-to-Boolean conversion did not parse the exact false string");
    expect_failure(operations, context, "streamfind.converters.scalar_to_boolean", Json::object(),
                   "numeric zero or one", {{"value", 2}});
    require(run(operations, context, "streamfind.inputs.constant_value",
                {{"value", {{"values", {1, 2}}}}}) == Json{{"values", {1, 2}}},
            "constant value did not preserve structured JSON");
    require(run(operations, context, "streamfind.operators.coalesce",
               Json::object(), {{"left", nullptr}, {"right", 7}}) == 7,
            "coalesce did not return the non-null value");
    expect_failure(operations, context, "streamfind.operators.coalesce", Json::object(),
                   "compatible scalar types", {{"left", 1}, {"right", "one"}});
    expect_failure(operations, context, "streamfind.operators.coalesce", Json::object(),
                   "must be a scalar value", {{"left", nullptr}, {"right", Json::object()}});
    require(run(operations, context, "streamfind.operators.if_value",
               Json::object(), {{"condition", true}, {"when_true", "selected"},
                                {"when_false", "other"}}) == "selected",
            "conditional value returned the unselected value");
    expect_failure(operations, context, "streamfind.operators.if_value", Json::object(),
                   "compatible output types",
                   {{"condition", true}, {"when_true", 1}, {"when_false", "one"}});
    require(run(operations, context, "streamfind.controls.assert",
               {{"message", "must hold"}}, {{"condition", true}}) == true,
            "successful assertion did not return true");
    expect_failure(operations, context, "streamfind.controls.assert",
                   {{"message", "input is invalid"}}, "input is invalid", {{"condition", false}});
    expect_failure(operations, context, "streamfind.controls.fail", {{"message", "requested failure"}},
                   "requested failure");
}

void expect_operation_failure(const OperationRegistry &operations, Context &context,
                              const std::string &id, Json parameters, std::string_view message) {
    const auto *operation = operations.find(id);
    require(operation != nullptr, "expected operation was not registered");
    bool matched = false;
    std::string actual = "operation completed successfully";
    try {
        static_cast<void>(operation->run_context(context, parameters, id, Json::object()));
    } catch (const std::exception &error) {
        actual = error.what();
        matched = actual.find(message) != std::string::npos;
    }
    if (!matched)
        throw std::runtime_error("operation " + id + " expected diagnostic containing '" +
                                 std::string(message) + "', got '" + actual + "'");
}

void verify_file_discovery(const OperationRegistry &operations, Context &context,
                           const std::filesystem::path &scratch) {
    const auto root = scratch / "Raw_Data";
    std::filesystem::create_directories(root / "2");
    std::filesystem::create_directories(root / "10");
    std::ofstream(root / "2" / "a.CSV").put('\n');
    std::ofstream(root / "2" / "b.csv").put('\n');
    std::ofstream(root / "10" / "z.CSV").put('\n');
    std::ofstream(root / "10" / "ignore.txt").put('\n');

    const auto found = run(operations, context, "streamfind.inputs.list_files",
        {{"root", root.string()}, {"pattern", "*.csv"}, {"recursive", true},
         {"case_sensitive", false}, {"max_entries", 100}, {"max_results", 10}});
    require(found == Json::array({"10/z.CSV", "2/a.CSV", "2/b.csv"}),
            "file discovery did not return normalized ordinal paths with explicit case folding");

    const auto sensitive = run(operations, context, "streamfind.inputs.list_files",
        {{"root", root.string()}, {"pattern", "*.csv"}, {"recursive", true},
         {"case_sensitive", true}, {"max_entries", 100}, {"max_results", 10}});
    require(sensitive == Json::array({"2/b.csv"}), "case-sensitive file discovery matched the wrong files");

    const auto empty = run(operations, context, "streamfind.inputs.list_files",
        {{"root", root.string()}, {"pattern", "*.missing"}, {"recursive", true},
         {"allow_empty", true}, {"max_entries", 100}, {"max_results", 10}});
    require(empty.empty(), "file discovery did not honor allow_empty");
    expect_operation_failure(operations, context, "streamfind.inputs.list_files",
        {{"root", root.string()}, {"pattern", "*.missing"}, {"recursive", true},
         {"max_entries", 100}, {"max_results", 10}}, "matched no files");
    expect_operation_failure(operations, context, "streamfind.inputs.list_files",
        {{"root", root.string()}, {"pattern", "*.csv"}, {"recursive", true},
         {"case_sensitive", false}, {"max_entries", 1}, {"max_results", 10}}, "max_entries=1");
}

Json run_csv_reader(const OperationRegistry &operations, Context &context, const Json &parameters) {
    const auto *reader = operations.find("streamfind.inputs.read_csv");
    require(reader != nullptr, "CSV reader operation was not registered");
    return reader->run_context(context, parameters, "csv-reader-contract", Json::object());
}

void verify_csv_reader(const OperationRegistry &operations, Context &context,
                       const std::filesystem::path &scratch) {
    const auto trace_path = scratch / "trace.csv";
    write_utf16_le(trace_path, "1.25\t10.5\r\n2.5\t20.25\r\n");
    const Json trace_parameters = {
        {"csv_input_path", trace_path.string()}, {"header", false}, {"delimiter", "\t"},
        {"encoding", "utf-16"}, {"column_names", {"x", "y"}},
        {"column_types", {"real", "real"}}, {"max_rows", 10}};
    const auto trace = run_csv_reader(operations, context, trace_parameters);
    require(trace.at("emitted_results").is_object() && !trace.at("emitted_results").empty(),
            "UTF-16 CSV reader did not publish its table result");
    require(context.output.table_rows == Json::array({{1.25, 10.5}, {2.5, 20.25}}),
            "headerless UTF-16 tab-separated CSV values were not parsed correctly");
    require(context.output.descriptor.at("source_size_bytes").get<std::uint64_t>() > 4 &&
                context.output.descriptor.at("reader_options").at("encoding") == "utf-16" &&
                context.output.descriptor.at("reader_options").at("parser") == "apache-arrow-csv",
            "CSV output descriptor omitted source and reader provenance");

    const auto utf8_path = scratch / "headered.csv";
    {
        std::ofstream output(utf8_path, std::ios::binary | std::ios::trunc);
        output << "name,value\nalpha,1\nbeta,2\n";
    }
    const auto utf8 = run_csv_reader(operations, context, {{"csv_input_path", utf8_path.string()}});
    require(!utf8.at("emitted_results").empty() &&
                context.output.table_rows == Json::array({{"alpha", 1}, {"beta", 2}}),
            "default headered UTF-8 CSV behavior did not remain available");

    auto too_many_rows = trace_parameters;
    too_many_rows["max_rows"] = 1;
    expect_operation_failure(operations, context, "streamfind.inputs.read_csv", too_many_rows,
                            "max_rows=1");
    expect_operation_failure(operations, context, "streamfind.inputs.read_csv",
        {{"csv_input_path", trace_path.string()}, {"header", false}}, "requires declared column_names");

    const auto malformed_path = scratch / "malformed.csv";
    write_utf16_le(malformed_path, "1.0\t2.0\r\nwrong\t3.0\r\n");
    auto malformed = trace_parameters;
    malformed["csv_input_path"] = malformed_path.string();
    expect_operation_failure(operations, context, "streamfind.inputs.read_csv", malformed,
                            malformed_path.string());
}

void verify_boolean_artifact_descriptor(const OperationRegistry &operations, Context &context) {
    require(run(operations, context, "streamfind.operators.boolean_not", Json::object(),
                {{"value", true}}) == false,
            "Boolean artifact fixture did not execute");
    const auto &artifact = context.output.descriptor.at("artifact");
    require(artifact.value("schema_version", 0) == 1 &&
                artifact.value("shape", std::string{}) == "scalar" &&
                artifact.value("element_type", std::string{}) == "boolean" &&
                artifact.value("nullable", true) == false,
            "Boolean logic output did not publish a strict scalar artifact descriptor");
}

void verify_numeric_operations(const OperationRegistry &operations, Context &context) {
    for (const auto *name : {"prepare_pair", "common_grid", "interpolate", "stack_rows", "matrix_shape",
                              "subtract_reference", "summarize_rows", "robust_baseline",
                              "detect_peaks", "match_peak", "integrate_interval", "summarize_measurements"}) {
        const auto *operation = operations.find(std::string("streamfind.array_operations.") + name);
        require(operation && operation->definition().execution_inputs.size() == 1 &&
                operation->definition().execution_outputs.size() == 1, "Missing numeric execution contract");
    }
    const auto grid = run(operations, context, "streamfind.array_operations.common_grid", Json::object(),
                          {{"coordinates", {{0, 1, 2, 3}, {1, 2, 4}}}});
    require(grid == Json({1, 2, 3}), "Common grid operation");
    const auto interpolated = run(operations, context, "streamfind.array_operations.interpolate", Json::object(),
                                  {{"x", {0, 2, 4}}, {"y", {0, 4, 8}}, {"grid", {1, 2, 3}}});
    require(interpolated == Json({2, 4, 6}), "Interpolation operation");
    const auto flat_matrix = run(operations, context, "streamfind.array_operations.stack_rows", Json::object(),
                                 {{"rows", {{2, 4}, {4, 8}}}});
    require(flat_matrix == Json({2, 4, 4, 8}) &&
            context.output.descriptor.at("artifact").at("dimensions") == Json({2, 2}), "Stack operation");
    const Json matrix = {{2, 4}, {4, 8}};
    const auto published = [&](const std::string &port) {
        const auto &bytes = context.output.port_bytes.at(port);
        return Json::parse(std::string(bytes.begin(), bytes.end()));
    };
    run(operations, context, "streamfind.array_operations.matrix_shape", Json::object(), {{"matrix", matrix}});
    require(published("row_count") == 2 && published("column_count") == 2, "Matrix shape operation");
    const auto difference = run(operations, context, "streamfind.array_operations.subtract_reference", Json::object(),
                                {{"matrix", matrix}, {"reference", {1, 2}}});
    require(difference == Json({1, 2, 3, 6}), "Reference subtraction operation");
    run(operations, context, "streamfind.array_operations.summarize_rows", Json::object(), {{"matrix", matrix}});
    require(published("mean") == Json({3, 6}), "Matrix column means");
    const auto peaks = run(operations, context, "streamfind.array_operations.detect_peaks",
                           {{"prominence_factor", 0}, {"distance", 1}, {"relative_height", 0.5}},
                           {{"x", {0, 1, 2, 3, 4}}, {"signal", {0, 2, 0, -2, 0}}});
    require(peaks.is_array() && peaks.size() == 2, "Signed peaks from coordinate and signal arrays");
    const auto area = run(operations, context, "streamfind.array_operations.integrate_interval",
                          {{"left", 0.5}, {"right", 1.5}}, {{"x", {0, 1, 2}}, {"y", {0, -2, 0}}});
    require(area == -1.5, "Signed integration operation");
    const auto summary = run(operations, context, "streamfind.array_operations.summarize_measurements",
                             Json::object(), {{"measurements", {1.0, nullptr, 3.0}}});
    require(summary.at("count") == 2 && summary.at("mean") == 2, "Measurement summary operation");
}

void verify_workflow_connection_types(const OperationRegistry &operations) {
    const auto workflow = [](Json operations_json, Json connections_json) {
        return Workflow::from_json({
            {"metadata", {{"name", "Logic connection contract"},
                           {"description", "Verify typed workflow data connections."},
                           {"schema_version", 3}, {"workflow_id", "logic-connection-contract"},
                           {"version", 1}, {"definition_revision", 1}}},
            {"operations", std::move(operations_json)},
            {"connections", std::move(connections_json)}});
    };

    auto arrays_to_table = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.select_paths"},
             {"parameters", {{"paths", {"sample-a.csv", "sample-b.csv"}}}}},
            {{"id", 2}, {"operation", "streamfind.inputs.select_paths"},
             {"parameters", {{"paths", {"sample-c.csv", "sample-d.csv"}}}}},
            {{"id", 3}, {"operation", "streamfind.converters.arrays_to_table"},
             {"parameters", {{"column_names", {"first_path", "second_path"}},
                             {"column_types", {"string", "string"}}}}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "selected_paths_result"},
             {"target_operation", 3}, {"target_port", "columns"}},
            {{"source_operation", 2}, {"source_port", "selected_paths_result"},
             {"target_operation", 3}, {"target_port", "columns"}}}));
    arrays_to_table.validate(operations);

    auto boolean_condition = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.if_value"},
             {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "value"},
                      {"target_operation", 2}, {"target_port", "condition"}}}));
    boolean_condition.validate(operations, false);

    auto configured_values = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.constant_value"},
             {"parameters", {{"value", 42}}}},
            {{"id", 2}, {"operation", "streamfind.inputs.constant_value"},
             {"parameters", {{"value", 41}}}},
            {{"id", 3}, {"operation", "streamfind.converters.json_to_real"},
             {"parameters", Json::object()}},
            {{"id", 4}, {"operation", "streamfind.converters.json_to_real"},
             {"parameters", Json::object()}},
            {{"id", 5}, {"operation", "streamfind.operators.greater_than"},
             {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "value"},
             {"target_operation", 4}, {"target_port", "value"}},
            {{"source_operation", 3}, {"source_port", "value"},
             {"target_operation", 5}, {"target_port", "left"}},
            {{"source_operation", 4}, {"source_port", "value"},
             {"target_operation", 5}, {"target_port", "right"}}}));
    configured_values.validate(operations);

    auto generic_value = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.if_value"},
             {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.operators.coalesce"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "value"},
                      {"target_operation", 3}, {"target_port", "left"}}}));
    generic_value.validate(operations, false);

    auto generic_value_to_string_parameter = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.constant_value"},
             {"parameters", {{"value", ";"}}}},
            {{"id", 2}, {"operation", "streamfind.inputs.read_csv"},
             {"parameters", {{"csv_input_path", "sample.csv"}}}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "value"},
                      {"target_operation", 2}, {"target_port", "parameter:delimiter"}}}));
    bool generic_parameter_rejected = false;
    try {
        generic_value_to_string_parameter.validate(operations, false);
    } catch (const Error &error) {
        generic_parameter_rejected = std::string_view(error.what()).find("incompatible value type") !=
            std::string_view::npos;
    }
    require(generic_parameter_rejected,
            "workflow validation accepted a generic JSON value for a string parameter without conversion");

    auto converted_parameter_value = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.constant_value"},
             {"parameters", {{"value", ";"}}}},
            {{"id", 2}, {"operation", "streamfind.converters.scalar_to_string"},
             {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.inputs.read_csv"},
             {"parameters", {{"csv_input_path", "sample.csv"}}}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 2}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "text"},
             {"target_operation", 3}, {"target_port", "parameter:delimiter"}}}));
    converted_parameter_value.validate(operations, false);

    auto incompatible_value = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.select_paths"},
             {"parameters", {{"paths", {"example.csv"}}}}},
            {{"id", 2}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "selected_paths_result"},
                      {"target_operation", 2}, {"target_port", "value"}}}));
    bool rejected = false;
    try {
        incompatible_value.validate(operations, false);
    } catch (const Error &error) {
        rejected = std::string_view(error.what()).find("incompatible contracts") != std::string_view::npos;
    }
    require(rejected, "workflow validation accepted a statically incompatible array-to-Boolean connection");

    auto integer_to_json = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.converters.scalar_to_integer"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.converters.json_to_real"}, {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "value"},
                      {"target_operation", 2}, {"target_port", "value"}}}));
    rejected = false;
    try { integer_to_json.validate(operations, false); }
    catch (const Error &error) {
        rejected = std::string_view(error.what()).find("incompatible contracts") != std::string_view::npos;
    }
    require(rejected, "workflow validation accepted an integer directly into JSON");

    auto explicit_conversions = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.converters.scalar_to_integer"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.converters.scalar_to_json"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.converters.json_to_real"}, {"parameters", Json::object()}},
            {{"id", 4}, {"operation", "streamfind.converters.integer_to_real"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"}, {"target_operation", 2}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "value"}, {"target_operation", 3}, {"target_port", "value"}},
            {{"source_operation", 1}, {"source_port", "value"}, {"target_operation", 4}, {"target_port", "value"}}}));
    explicit_conversions.validate(operations, false);

    auto implicit_integer_to_real = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.converters.scalar_to_integer"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.less_than"}, {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "value"},
                      {"target_operation", 2}, {"target_port", "left"}}}));
    rejected = false;
    try {
        implicit_integer_to_real.validate(operations, false);
    } catch (const Error &error) {
        rejected = std::string_view(error.what()).find("incompatible contracts") != std::string_view::npos;
    }
    require(rejected,
            "workflow validation accepted an integer-to-real connection without an explicit converter");

    const auto *equal_operation = operations.find("streamfind.operators.equal");
    const auto *greater_than_operation = operations.find("streamfind.operators.greater_than");
    const auto *approx_equal_operation = operations.find("streamfind.operators.approx_equal");
    const auto *in_range_operation = operations.find("streamfind.operators.in_range");
    const auto *arrays_operation = operations.find("streamfind.converters.arrays_to_table");
    const auto *record_operation = operations.find("streamfind.converters.record_to_table");
    const auto *and_operation = operations.find("streamfind.operators.boolean_and");
    const auto *append_rows_operation = operations.find("streamfind.table_operations.bind_table_rows");
    const auto has_port = [](const Operation *operation, std::string_view id) {
        return operation && std::any_of(operation->definition().input_ports.begin(),
            operation->definition().input_ports.end(), [&](const OperationDefinition::Port &port) {
                return port.id == id;
            });
    };
    require(equal_operation && equal_operation->definition().parameters.definitions.size() == 2 &&
                equal_operation->definition().input_ports.size() == 2 &&
                has_port(equal_operation, "left") && has_port(equal_operation, "right"),
            "equality operands are not declared as typed input ports");
    require(greater_than_operation && greater_than_operation->definition().parameters.definitions.size() == 2 &&
                greater_than_operation->definition().input_ports.size() == 2 &&
                has_port(greater_than_operation, "left") && has_port(greater_than_operation, "right"),
            "greater-than operands are not declared as typed input ports");
    require(approx_equal_operation && approx_equal_operation->definition().parameters.definitions.size() == 4 &&
                approx_equal_operation->definition().input_ports.size() == 2 &&
                has_port(approx_equal_operation, "left") && has_port(approx_equal_operation, "right"),
            "approximate equality does not separate tolerance parameters from operand inputs");
    require(in_range_operation && in_range_operation->definition().parameters.definitions.size() == 4 &&
                in_range_operation->definition().input_ports.size() == 3 &&
                has_port(in_range_operation, "value") && has_port(in_range_operation, "minimum") &&
                has_port(in_range_operation, "maximum"),
            "range bounds and tested value are not declared as typed input ports");
    const auto find_port = [](const Operation *operation, std::string_view id) -> const OperationDefinition::Port * {
        if (!operation) return nullptr;
        const auto &ports = operation->definition().input_ports;
        const auto port = std::find_if(ports.begin(), ports.end(), [&](const OperationDefinition::Port &candidate) {
            return candidate.id == id;
        });
        return port == ports.end() ? nullptr : &*port;
    };
    const auto *arrays_columns = find_port(arrays_operation, "columns");
    require(arrays_operation && arrays_operation->definition().input_ports.size() == 1 &&
                arrays_columns && arrays_columns->cardinality == "many" &&
                arrays_columns->schema.value("type", std::string{}) == "array" &&
                arrays_columns->schema.value("x-streamfind-allow-any-array", false) &&
                arrays_operation->definition().parameters.definitions.size() == 5 &&
                arrays_operation->definition().output_ports.size() == 1 &&
                arrays_operation->definition().output_ports.front().schema.value("type", std::string{}) == "table",
            "arrays-to-table does not declare ordered array connections, schema parameters, and table output");
    require(record_operation && find_port(record_operation, "record") &&
                record_operation->definition().parameters.definitions.size() == 4,
            "record-to-table does not separate record input from schema parameters");
    require(and_operation && find_port(and_operation, "values") &&
                find_port(and_operation, "values")->cardinality == "many",
            "Boolean AND does not declare a many-valued Boolean input");
    require(append_rows_operation && append_rows_operation->definition().input_ports.size() == 1 &&
                append_rows_operation->definition().parameters.definitions.size() == 2 &&
                find_port(append_rows_operation, "tables") &&
                find_port(append_rows_operation, "tables")->cardinality == "many",
            "append-table-rows must accept only an ordered many-valued table input");

    auto boolean_equality = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 4}, {"operation", "streamfind.converters.scalar_to_json"}, {"parameters", Json::object()}},
            {{"id", 5}, {"operation", "streamfind.converters.scalar_to_json"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.operators.equal"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 4}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "value"},
             {"target_operation", 5}, {"target_port", "value"}},
            {{"source_operation", 4}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "left"}},
            {{"source_operation", 5}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "right"}}}));
    boolean_equality.validate(operations, false);

    auto dynamic_numeric_comparison = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.if_value"},
             {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.if_value"},
             {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.operators.less_than"}, {"parameters", Json::object()}},
            {{"id", 4}, {"operation", "streamfind.converters.json_to_real"}, {"parameters", Json::object()}},
            {{"id", 5}, {"operation", "streamfind.converters.json_to_real"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 4}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "value"},
             {"target_operation", 5}, {"target_port", "value"}},
            {{"source_operation", 4}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "left"}},
            {{"source_operation", 5}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "right"}}}));
    dynamic_numeric_comparison.validate(operations, false);

    auto many_boolean_inputs = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.operators.boolean_and"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "values"}},
            {{"source_operation", 2}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "values"}}}));
    many_boolean_inputs.validate(operations, false);

    auto multiple_single_inputs = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.operators.boolean_not"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "value"}},
            {{"source_operation", 2}, {"source_port", "value"},
             {"target_operation", 3}, {"target_port", "value"}}}));
    rejected = false;
    try {
        multiple_single_inputs.validate(operations, false);
    } catch (const Error &error) {
        rejected = std::string_view(error.what()).find("more than one connection") != std::string_view::npos;
    }
    require(rejected, "workflow validation allowed multiple connections to a single-valued input");

    auto many_table_inputs = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.table_operations.bind_table_rows"}, {"parameters", Json::object()}},
            {{"id", 2}, {"operation", "streamfind.table_operations.bind_table_rows"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "streamfind.table_operations.bind_table_rows"}, {"parameters", Json::object()}}}),
        Json::array({
            {{"source_operation", 1}, {"source_port", "table"},
             {"target_operation", 3}, {"target_port", "tables"}},
            {{"source_operation", 2}, {"source_port", "table"},
             {"target_operation", 3}, {"target_port", "tables"}}}));
    many_table_inputs.validate(operations, false);

    auto incompatible_scalar_input = workflow(
        Json::array({
            {{"id", 1}, {"operation", "streamfind.inputs.select_paths"},
             {"parameters", {{"paths", {"example.csv"}}}}},
            {{"id", 2}, {"operation", "streamfind.operators.equal"}, {"parameters", Json::object()}}}),
        Json::array({{{"source_operation", 1}, {"source_port", "selected_paths_result"},
                      {"target_operation", 2}, {"target_port", "left"}}}));
    rejected = false;
    try {
        incompatible_scalar_input.validate(operations, false);
    } catch (const Error &error) {
        rejected = std::string_view(error.what()).find("incompatible contracts") != std::string_view::npos;
    }
    require(rejected, "workflow validation accepted an array connection to a scalar comparison input");
}

}  // namespace streamfind::workflow_logic_contract_detail

int main() {
    try {
        const auto scratch = streamfind::workflow_logic_contract_detail::create_test_directory();
        struct ScratchCleanup {
            std::filesystem::path path;
            ~ScratchCleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(path, ignored);
            }
        } cleanup{scratch};
        const auto catalogue = streamfind::catalogue::load(STREAMFIND_CATALOGUE_PATH);
        streamfind::workflow_logic_contract_detail::require(catalogue.has_value(),
            "generated core catalogue could not be loaded");
        streamfind::OperationRegistry operations;
        streamfind::core_operations::register_operations(*catalogue, operations);
        streamfind::workflow_logic_contract_detail::Context context;
        streamfind::workflow_logic_contract_detail::verify_boolean_and_comparison(operations, context);
        streamfind::workflow_logic_contract_detail::verify_numeric_predicates(operations, context);
        streamfind::workflow_logic_contract_detail::verify_selection_and_failures(operations, context);
        streamfind::workflow_logic_contract_detail::verify_file_discovery(operations, context, scratch);
        streamfind::workflow_logic_contract_detail::verify_csv_reader(operations, context, scratch);
        streamfind::workflow_logic_contract_detail::verify_boolean_artifact_descriptor(operations, context);
        streamfind::workflow_logic_contract_detail::verify_numeric_operations(operations, context);
        streamfind::workflow_logic_contract_detail::verify_workflow_connection_types(operations);
        std::cout << "workflow logic contract passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
