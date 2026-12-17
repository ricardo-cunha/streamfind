#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <arrow/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>

#include "streamfind/catalogue.hpp"
#include "streamfind/core_operations.hpp"
#include "streamfind/data_proxy_protocol.hpp"
#include "streamfind/data_proxy_output_sink.hpp"
#include "streamfind/operation_execution_context.hpp"
#include "streamfind/project.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace streamfind::table_column_binding_contract_detail {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

void require_arrow(const arrow::Status &status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}

void write_arrow_file(const std::filesystem::path &path,
                      const std::shared_ptr<arrow::Schema> &schema,
                      const std::vector<std::shared_ptr<arrow::RecordBatch>> &batches) {
    auto output_result = arrow::io::FileOutputStream::Open(path.string());
    if (!output_result.ok()) throw std::runtime_error(output_result.status().ToString());
    const auto output = *output_result;
    auto writer_result = arrow::ipc::MakeFileWriter(output, schema);
    if (!writer_result.ok()) throw std::runtime_error(writer_result.status().ToString());
    const auto writer = *writer_result;
    for (const auto &batch : batches) require_arrow(writer->WriteRecordBatch(*batch));
    require_arrow(writer->Close());
    require_arrow(output->Close());
}

std::intptr_t open_read_handle(const std::filesystem::path &path) {
#ifdef _WIN32
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open Arrow input fixture");
    return reinterpret_cast<std::intptr_t>(handle);
#else
    const auto handle = ::open(path.c_str(), O_RDONLY);
    if (handle < 0) throw std::runtime_error("cannot open Arrow input fixture");
    return handle;
#endif
}

std::shared_ptr<arrow::RecordBatch> string_batch(
    const std::shared_ptr<arrow::Schema> &schema,
    const std::vector<std::string> &values) {
    arrow::StringBuilder builder;
    for (const auto &value : values) require_arrow(builder.Append(value));
    std::shared_ptr<arrow::Array> array;
    require_arrow(builder.Finish(&array));
    return arrow::RecordBatch::Make(schema, static_cast<std::int64_t>(values.size()), {array});
}

std::shared_ptr<arrow::RecordBatch> integer_batch(
    const std::shared_ptr<arrow::Schema> &schema,
    const std::vector<std::int64_t> &values) {
    arrow::Int64Builder builder;
    for (const auto value : values) require_arrow(builder.Append(value));
    std::shared_ptr<arrow::Array> array;
    require_arrow(builder.Finish(&array));
    return arrow::RecordBatch::Make(schema, static_cast<std::int64_t>(values.size()), {array});
}

std::shared_ptr<arrow::RecordBatch> xy_batch(
    const std::shared_ptr<arrow::Schema> &schema,
    const std::vector<std::optional<double>> &x_values,
    const std::vector<std::optional<double>> &y_values) {
    require(x_values.size() == y_values.size(), "x/y fixture arrays must have matching lengths");
    arrow::DoubleBuilder x_builder;
    arrow::DoubleBuilder y_builder;
    for (std::size_t row = 0; row < x_values.size(); ++row) {
        if (x_values[row]) require_arrow(x_builder.Append(*x_values[row]));
        else require_arrow(x_builder.AppendNull());
        if (y_values[row]) require_arrow(y_builder.Append(*y_values[row]));
        else require_arrow(y_builder.AppendNull());
    }
    std::shared_ptr<arrow::Array> x_array;
    std::shared_ptr<arrow::Array> y_array;
    require_arrow(x_builder.Finish(&x_array));
    require_arrow(y_builder.Finish(&y_array));
    return arrow::RecordBatch::Make(schema, static_cast<std::int64_t>(x_values.size()),
                                    {x_array, y_array});
}

class CapturingOutput final : public OperationOutputSink {
public:
    Json begin(const Json &descriptor) override {
        if (descriptor.value("kind", std::string{}) == "table") output_descriptor = descriptor;
        const auto handle = "column-binding-output-" + std::to_string(++next_handle);
        descriptors.emplace(handle, descriptor);
        return {{"output_handle", handle}};
    }
    void write(const std::string &handle, std::uint64_t,
               const std::vector<unsigned char> &bytes) override {
        require(descriptors.contains(handle), "operation wrote an unknown output handle");
        require(descriptors.at(handle).value("kind", std::string{}) == "json" ||
                    descriptors.at(handle).value("format", std::string{}) == "table-segments",
                "column binder encoded table rows instead of writing Arrow batches");
        auto &payload = json_payloads[handle];
        payload.insert(payload.end(), bytes.begin(), bytes.end());
    }
    void write_table_batch(const std::string &handle, std::uint64_t sequence,
                           const std::shared_ptr<arrow::RecordBatch> &batch) override {
        require(descriptors.contains(handle) &&
                    descriptors.at(handle).value("kind", std::string{}) == "table",
                "column binder used an unknown table output handle");
        require(sequence == batches.size(), "column binder emitted an invalid batch sequence");
        batches.push_back(batch);
    }
    Json finish(const std::string &handle, const Json &metadata) override {
        require(descriptors.contains(handle), "operation finished an unknown output handle");
        finish_metadata = metadata;
        const auto kind = descriptors.at(handle).value("kind", std::string{});
        const auto result_id = kind == "table" ? "bound-result" : "json-result-" + std::to_string(++json_result_count);
        descriptor_by_result[result_id] = descriptors.at(handle);
        if (json_payloads.contains(handle)) payload_by_result[result_id] = json_payloads.at(handle);
        Json reference{{"result_id", result_id}};
        if (descriptors.at(handle).contains("artifact"))
            reference["artifact"] = descriptors.at(handle).at("artifact");
        return reference;
    }
    void abort(const std::string &, const std::string &reason) override {
        abort_reason = reason;
    }

    Json output_descriptor = Json::object();
    Json finish_metadata = Json::object();
    std::unordered_map<std::string, Json> descriptors;
    std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
    std::unordered_map<std::string, std::vector<unsigned char>> json_payloads;
    std::unordered_map<std::string, std::vector<unsigned char>> payload_by_result;
    std::unordered_map<std::string, Json> descriptor_by_result;
    std::string abort_reason;
    std::size_t next_handle{0};
    std::size_t json_result_count{0};
};

class BindingContext final : public OperationExecutionContext {
public:
    BindingContext(Json descriptors, std::unordered_map<std::string, std::filesystem::path> paths)
        : descriptors_(std::move(descriptors)), paths_(std::move(paths)) {}

    std::string operation_instance() const override { return "column-binding-test"; }
    int workflow_revision() const override { return 4; }
    void log(std::string_view) override {}
    Json resolve_inputs(const Json &inputs) override { return inputs; }
    Json request_data(const data_proxy::Envelope &request) override {
        const auto method = request.payload.value("method", std::string{});
        const auto result_id = request.payload.value("result_id", std::string{});
        if (method == "describe_result") {
            const auto found = descriptors_.find(result_id);
            if (found == descriptors_.end()) throw std::runtime_error("unknown Arrow result descriptor");
            return data_proxy::response(request, found.value()).to_json();
        }
        if (method == "lease_result_input") {
            if (!paths_.contains(result_id)) throw std::runtime_error("unknown Arrow result file");
            pending_result_id_ = result_id;
            return data_proxy::response(request, {{"lease_id", "read-" + result_id}}).to_json();
        }
        throw std::runtime_error("unexpected result-store request: " + method);
    }
    std::intptr_t receive_result_input_handle() override {
        if (pending_result_id_.empty()) throw std::runtime_error("no input read was granted");
        const auto id = std::exchange(pending_result_id_, {});
        return open_read_handle(paths_.at(id));
    }
    std::string data_proxy_session_id() const override { return "column-binding-session"; }
    std::string data_proxy_run_id() const override { return "column-binding-run"; }
    bool has_output_sink() const override { return true; }
    std::string computation_key() const override { return {}; }
    OperationOutputSink &outputs() override { return output; }
    void report_progress(double, std::string_view) override {}
    void report_event(std::string_view, const Json &) override {}
    bool cancellation_requested() const override { return false; }

    CapturingOutput output;

private:
    Json descriptors_;
    std::unordered_map<std::string, std::filesystem::path> paths_;
    std::string pending_result_id_;
};

Json descriptor(std::uint64_t rows, const std::string &name, const std::string &type) {
    return {{"state", "published"}, {"kind", "table"}, {"format", "arrow-ipc-file"},
            {"row_count", rows}, {"schema", {{{"name", name}, {"type", type}}}}};
}

Json multi_column_descriptor(std::uint64_t rows, Json schema) {
    return {{"state", "published"}, {"kind", "table"}, {"format", "arrow-ipc-file"},
            {"row_count", rows}, {"schema", std::move(schema)}};
}

Json published_json(const CapturingOutput &output, const Json &reference) {
    const auto id = reference.at("result_id").get<std::string>();
    const auto found = output.payload_by_result.find(id);
    require(found != output.payload_by_result.end(), "JSON result payload was not captured");
    return Json::parse(std::string(found->second.begin(), found->second.end()));
}

void verify_array_conversions(const OperationRegistry &operations,
                              const std::filesystem::path &xy_path) {
    const Json schema = Json::array({
        {{"name", "time"}, {"type", "real"}, {"nullable", true}},
        {{"name", "signal"}, {"type", "real"}, {"nullable", true}}});
    const auto x_ref = Json{{"result_id", "xy-source"}, {"output_port_id", "table"}};
    BindingContext context({{"xy-source", multi_column_descriptor(4, schema)}}, {{"xy-source", xy_path}});
    const auto *paired = operations.find("streamfind.converters.table_xy_to_arrays");
    require(paired != nullptr, "paired table-to-array operation is not registered");
    const Json parameters{{"x_column", "time"}, {"y_column", "signal"},
                          {"x_values_definition", "retention time (min)"},
                          {"y_values_definition", "detector response (mAU)"},
                          {"null_policy", "drop_pair"}, {"max_rows", 10}};
    const auto result = paired->run_context(context, parameters, "7", {{"table", x_ref}});
    const auto &emitted = result.at("emitted_results");
    const auto source_rows = published_json(context.output, emitted.at("source_rows"));
    const auto x_values = published_json(context.output, emitted.at("x_values"));
    const auto y_values = published_json(context.output, emitted.at("y_values"));
    require(source_rows == Json::array({1, 4}) && x_values == Json::array({1.0, 4.0}) &&
                y_values == Json::array({10.0, 40.0}),
            "paired conversion did not use one shared source-row selection");
    const auto &x_artifact = emitted.at("x_values").at("artifact");
    const auto &y_artifact = emitted.at("y_values").at("artifact");
    require(x_artifact.value("meaning", std::string{}) == "retention time (min)" &&
                y_artifact.value("meaning", std::string{}) == "detector response (mAU)" &&
                x_artifact.at("dimensions") == Json::array({2}) &&
                y_artifact.at("dimensions") == Json::array({2}) &&
                x_artifact.at("axes").at(0).at("coordinates_result_id") ==
                    emitted.at("source_rows").at("result_id") &&
                y_artifact.at("axes").at(0).at("coordinates_result_id") ==
                    emitted.at("source_rows").at("result_id"),
            "paired arrays did not publish matching dimensions, meanings, and shared coordinates");
    const auto &provenance = context.output.finish_metadata.at("provenance");
    require(provenance.at("source_result_id") == "xy-source" &&
                provenance.at("source_row_numbering") == "one_based_table_row",
            "paired output did not retain source table provenance");

    BindingContext single_context({{"xy-source", multi_column_descriptor(4, schema)}},
                                  {{"xy-source", xy_path}});
    const auto *single = operations.find("streamfind.converters.table_column_to_array");
    require(single != nullptr, "single table-column conversion is not registered");
    const auto single_result = single->run_context(single_context,
        {{"column_name", "signal"}, {"values_definition", "detector response (mAU)"},
         {"null_policy", "drop_pair"}, {"max_rows", 10}}, "8", {{"table", x_ref}});
    require(published_json(single_context.output, single_result.at("emitted_results").at("source_rows")) ==
                Json::array({1, 3, 4}) &&
            published_json(single_context.output, single_result.at("emitted_results").at("values")) ==
                Json::array({10.0, 30.0, 40.0}),
            "single-column conversion did not retain the original row positions after null filtering");

    BindingContext fail_context({{"xy-source", multi_column_descriptor(4, schema)}},
                                {{"xy-source", xy_path}});
    auto fail_parameters = parameters;
    fail_parameters["null_policy"] = "fail";
    bool null_rejected = false;
    try {
        static_cast<void>(paired->run_context(fail_context, fail_parameters, "9", {{"table", x_ref}}));
    } catch (const std::exception &error) {
        null_rejected = std::string_view(error.what()).find("one-based row 2") != std::string_view::npos;
    }
    require(null_rejected && fail_context.output.descriptors.empty(),
            "fail null policy published outputs or omitted the source row diagnostic");
}

void verify_json_to_table_conversions(const OperationRegistry &operations) {
    const auto *arrays = operations.find("streamfind.converters.arrays_to_table");
    const auto *record = operations.find("streamfind.converters.record_to_table");
    require(arrays != nullptr && record != nullptr, "JSON-to-table conversion operations are not registered");
    const Json names = {"time", "signal", "source_rows"};
    const Json types = {"real", "real", "integer"};
    BindingContext arrays_context(Json::object(), {});
    const auto arrays_result = arrays->run_context(arrays_context,
        {{"column_names", names}, {"column_types", types}, {"max_rows", 10}}, "10",
        {{"columns", Json::array({
            {{"result_id", "time-values"}, {"payload", {1.0, 2.0}}},
            {{"result_id", "signal-values"}, {"payload", {4.0, 5.0}}},
            {{"result_id", "source-row-values"}, {"payload", {3, 4}}}})}});
    require(arrays_result.at("emitted_results").at("table").at("result_id") == "bound-result" &&
                arrays_context.output.output_descriptor.at("schema").size() == 3 &&
                arrays_context.output.batches.size() == 1,
            "arrays-to-table conversion did not preserve the declared schema and rows");
    const auto output_batch = arrays_context.output.batches.front();
    require(output_batch->schema()->field(0)->name() == "time" &&
                output_batch->schema()->field(2)->name() == "source_rows" &&
                std::static_pointer_cast<arrow::DoubleArray>(output_batch->column(1))->Value(1) == 5.0 &&
                std::static_pointer_cast<arrow::Int64Array>(output_batch->column(2))->Value(0) == 3,
            "arrays-to-table conversion changed row ordering, names, or explicit types");

    BindingContext mismatch_context(Json::object(), {});
    bool mismatch_rejected = false;
    try {
        static_cast<void>(arrays->run_context(mismatch_context,
            {{"column_names", names}, {"column_types", types}, {"max_rows", 10}}, "11",
            {{"columns", Json::array({
                {{"result_id", "time-values"}, {"payload", {1.0, 2.0}}},
                {{"result_id", "signal-values"}, {"payload", {4.0}}},
                {{"result_id", "source-row-values"}, {"payload", {3, 4}}}})}}));
    } catch (const std::exception &error) {
        mismatch_rejected = std::string_view(error.what()).find("same row count") != std::string_view::npos;
    }
    require(mismatch_rejected && mismatch_context.output.descriptors.empty(),
            "arrays-to-table accepted unequal lengths or allocated output before validation");

    BindingContext paths_context(Json::object(), {});
    const auto paths_result = arrays->run_context(paths_context,
        {{"column_names", {"path"}}, {"column_types", {"string"}}, {"max_rows", 10}}, "12",
        {{"columns", Json::array({{{"result_id", "discovered-paths"},
                                   {"payload", {"sample-a.csv", "sample-b.csv"}}}})}});
    require(paths_result.at("emitted_results").contains("table") &&
                paths_context.output.batches.size() == 1 &&
                paths_context.output.batches.front()->schema()->field(0)->name() == "path" &&
                std::static_pointer_cast<arrow::StringArray>(
                    paths_context.output.batches.front()->column(0))->GetString(1) == "sample-b.csv",
            "arrays-to-table did not accept a connected single-column array");

    BindingContext record_context(Json::object(), {});
    const auto record_result = record->run_context(record_context,
        {{"column_names", {"time", "signal"}}, {"column_types", {"real", "real"}}},
        "13", {{"record", {{"result_id", "selected-record"},
                            {"payload", {{"time", 1.5}, {"signal", nullptr}}}}}});
    require(record_result.at("emitted_results").at("table").at("result_id") == "bound-result" &&
                record_context.output.batches.size() == 1 &&
                record_context.output.batches.front()->num_rows() == 1 &&
                record_context.output.batches.front()->column(1)->IsNull(0),
            "record-to-table did not preserve its nullable value and one-row schema");
}

void verify_append_table_rows(const OperationRegistry &operations,
                              const std::filesystem::path &xy_path) {
    const auto *append = operations.find("streamfind.table_operations.bind_table_rows");
    require(append != nullptr, "append-table-rows operation is not registered");
    const Json schema = Json::array({
        {{"name", "time"}, {"type", "real"}, {"nullable", true}},
        {{"name", "signal"}, {"type", "real"}, {"nullable", true}}});
    auto source_descriptor = multi_column_descriptor(4, schema);
    source_descriptor["payload_size"] = 4096;
    BindingContext context(
        {{"first-table", source_descriptor}, {"second-table", source_descriptor},
         {"third-table", source_descriptor}},
        {{"first-table", xy_path}, {"second-table", xy_path}, {"third-table", xy_path}});
    const auto result = append->run_context(context, Json::object(), "append-table-rows-contract",
        {{"tables", {{{"result_id", "first-table"}},
                     {{"result_id", "second-table"}},
                     {{"result_id", "third-table"}}}}});
    require(result.at("emitted_results").contains("table") &&
                result.at("source_table_count") == 3,
            "append-table-rows did not publish the result for all three inputs");
    require(context.output.output_descriptor.at("schema") == schema &&
                context.output.output_descriptor.at("schema").size() == 2,
            "append-table-rows changed the source columns or added metadata columns");
    const auto &lineage = context.output.output_descriptor.at("provenance").at("lineage_inputs");
    require(lineage.size() == 3 &&
                std::all_of(lineage.begin(), lineage.end(), [](const Json &input) {
                    return input.value("source_port", std::string{}) == "table" &&
                           input.value("target_port", std::string{}) == "tables";
                }),
            "append-table-rows did not record table-to-tables input lineage");
    const Json expected_segments = {"first-table", "second-table", "third-table"};
    const auto &reference = result.at("emitted_results").at("table");
    const auto id = reference.at("result_id").get<std::string>();
    require(context.output.batches.empty() &&
                context.output.output_descriptor.at("format") == "table-segments" &&
                context.output.output_descriptor.at("row_count") == 12 &&
                context.output.output_descriptor.at("segments") == expected_segments &&
                Json::parse(context.output.payload_by_result.at(id)) == expected_segments,
            "append-table-rows must publish ordered references without copying source batches");
}

void verify_append_arrays(const OperationRegistry &operations) {
    const auto *append = operations.find("streamfind.array_operations.append_real_arrays");
    require(append != nullptr, "append-real-arrays operation is not registered");
    const Json artifact = {{"shape", "array"}, {"element_type", "float64"},
                           {"element_nullable", false}, {"dimensions", {2}}};
    BindingContext context({{"first-array", {{"artifact", artifact}}},
                            {"second-array", {{"artifact", artifact}}}}, {});
    const auto result = append->run_context(context, Json::object(), "array-append-contract",
        {{"arrays", {{{"result_id", "first-array"}}, {{"result_id", "second-array"}}}}});
    const auto &reference = result.at("emitted_results").at("values");
    const auto id = reference.at("result_id").get<std::string>();
    require(reference.at("artifact").at("dimensions") == Json::array({4}) &&
                Json::parse(context.output.payload_by_result.at(id)) == Json::array({"first-array", "second-array"}),
            "array append did not publish ordered references and the combined length");
}

void verify_table_row_record_conversion(const OperationRegistry &operations,
                                        const std::filesystem::path &xy_path) {
    const auto *operation = operations.find("streamfind.converters.table_row_to_record");
    require(operation != nullptr, "table-row-to-record operation is not registered");
    const Json schema = Json::array({
        {{"name", "time"}, {"type", "real"}, {"nullable", true}},
        {{"name", "signal"}, {"type", "real"}, {"nullable", true}}});
    BindingContext context({{"xy-source", multi_column_descriptor(4, schema)}}, {{"xy-source", xy_path}});
    const auto result = operation->run_context(context, {{"row_index", 3}}, "13",
        {{"table", {{"result_id", "xy-source"}, {"output_port_id", "table"}}}});
    const auto &reference = result.at("emitted_results").at("record");
    require(published_json(context.output, reference) == Json({{"time", 4.0}, {"signal", 40.0}}) &&
                reference.at("artifact").value("shape", std::string{}) == "record" &&
                reference.at("artifact").at("fields").size() == 2 &&
                context.output.finish_metadata.at("provenance").at("source_row") == 4,
            "table-row-to-record did not publish typed fields and original row provenance");
}

void run_case(const Operation &binding,
              const std::filesystem::path &left_path,
              const std::filesystem::path &right_path,
              std::uint64_t row_count,
              const std::vector<std::string> &left_values,
              const std::vector<std::int64_t> &right_values) {
    BindingContext context(
        {{"left", descriptor(row_count, "left_name", "string")},
         {"right", descriptor(row_count, "right_value", "integer")}},
        {{"left", left_path}, {"right", right_path}});
    const auto result = binding.run_context(context, Json::object(), "3", {
        {"left_table", {{"result_id", "left"}, {"output_port_id", "table"}}},
        {"right_table", {{"result_id", "right"}, {"output_port_id", "table"}}}});
    require(result.at("emitted_results").at("table").at("result_id") == "bound-result",
            "column binder did not return the published table result");
    require(context.output.abort_reason.empty(), "column binder aborted a valid result");
    const auto expected_schema = arrow::schema({arrow::field("left_name", arrow::utf8()),
                                                arrow::field("right_value", arrow::int64())});
    require(context.output.output_descriptor.at("row_count") == row_count,
            "column binder changed the declared row count");
    require(context.output.batches.size() == (row_count == 0 ? 0 : 1),
            "column binder emitted an unexpected number of logical windows");
    std::vector<std::string> observed_left;
    std::vector<std::int64_t> observed_right;
    for (const auto &batch : context.output.batches) {
        require(batch->schema()->Equals(*expected_schema), "column binder changed schema order or Arrow types");
        const auto names = std::static_pointer_cast<arrow::StringArray>(batch->column(0));
        const auto values = std::static_pointer_cast<arrow::Int64Array>(batch->column(1));
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            observed_left.push_back(names->GetString(row));
            observed_right.push_back(values->Value(row));
        }
    }
    require(observed_left == left_values && observed_right == right_values,
            "column binder did not concatenate values by row position");
}

void verify_receiving_schema() {
    OperationDefinition definition;
    definition.id = "streamfind.table_operations.example_typed_consumer";
    OperationDefinition::Port port;
    port.id = "typed_input";
    port.schema = {
        {"type", "table"},
        {"properties", {
            {"identity", {{"type", "array"}, {"items", {{"type", "string"}, {"x-streamfind-nullable", false}}}}},
            {"diagnostic", {{"type", "array"}, {"items", {{"type", "real"}, {"x-streamfind-required", false}}}}},
        }}};
    definition.input_ports.push_back(std::move(port));
    bool ran = false;
    const Operation consumer(std::move(definition),
        [&](OperationExecutionContext &, const Json &, const std::string &, const Json &) {
            ran = true;
            return Json::object();
        });
    const auto run = [&](Json schema) {
        auto source = descriptor(0, "identity", "string");
        source["schema"] = std::move(schema);
        BindingContext context({{"source", std::move(source)}}, {});
        return consumer.run_context(context, Json::object(), "3",
                                    {{"typed_input", {{"result_id", "source"}}}});
    };
    const Json valid{{{"name", "extra"}, {"type", "boolean"}},
                     {{"name", "identity"}, {"type", "string"}, {"nullable", false}}};
    run(valid);
    require(ran, "consumer rejected a typed empty table with an optional column absent");
    for (const auto *failure : {"missing", "incompatible", "non-nullable"}) {
        ran = false;
        auto invalid = valid;
        if (std::string_view(failure) == "missing") invalid.erase(1);
        else if (std::string_view(failure) == "incompatible") invalid[1]["type"] = "integer";
        else invalid[1]["nullable"] = true;
        bool rejected = false;
        try {
            run(invalid);
        } catch (const Error &error) {
            rejected = std::string_view(error.what()).find(failure) != std::string_view::npos;
        }
        require(rejected && !ran, "typed consumer ran despite incompatible input schema");
    }
}

}  // namespace streamfind::table_column_binding_contract_detail

int main() {
    using namespace streamfind::table_column_binding_contract_detail;
    const auto project_directory = std::filesystem::path(STREAMFIND_TEST_REPO_ROOT) / "tmp" / "projects";
    std::filesystem::create_directories(project_directory);
    const auto left_path = project_directory / "column-binding-left.arrow";
    const auto right_path = project_directory / "column-binding-right.arrow";
    const auto empty_left_path = project_directory / "column-binding-empty-left.arrow";
    const auto empty_right_path = project_directory / "column-binding-empty-right.arrow";
    const auto xy_path = project_directory / "workflow-array-conversion.arrow";
    try {
        const auto entries = streamfind::catalogue::load(STREAMFIND_CATALOGUE_PATH);
        require(entries.has_value(), "runtime catalogue could not be loaded");
        streamfind::OperationRegistry operations;
        streamfind::core_operations::register_operations(*entries, operations);
        const auto *binding = operations.find("streamfind.table_operations.bind_table_columns");
        require(binding != nullptr, "generic column-binding operation is not registered");

        const auto left_schema = arrow::schema({arrow::field("left_name", arrow::utf8())});
        const auto right_schema = arrow::schema({arrow::field("right_value", arrow::int64())});
        write_arrow_file(left_path, left_schema, {string_batch(left_schema, {"row-a"}),
                                                  string_batch(left_schema, {"row-b", "row-c"})});
        write_arrow_file(right_path, right_schema, {integer_batch(right_schema, {10, 20}),
                                                    integer_batch(right_schema, {30})});
        run_case(*binding, left_path, right_path, 3,
                 {"row-a", "row-b", "row-c"}, {10, 20, 30});

        write_arrow_file(empty_left_path, left_schema, {});
        write_arrow_file(empty_right_path, right_schema, {});
        run_case(*binding, empty_left_path, empty_right_path, 0, {}, {});
        verify_receiving_schema();

        const auto xy_schema = arrow::schema({arrow::field("time", arrow::float64()),
                                              arrow::field("signal", arrow::float64())});
        write_arrow_file(xy_path, xy_schema, {
            xy_batch(xy_schema, {1.0, 2.0}, {10.0, std::nullopt}),
            xy_batch(xy_schema, {std::nullopt, 4.0}, {30.0, 40.0})});
        verify_array_conversions(operations, xy_path);
        verify_json_to_table_conversions(operations);
        verify_append_table_rows(operations, xy_path);
        verify_append_arrays(operations);
        verify_table_row_record_conversion(operations, xy_path);

        std::error_code ignored;
        for (const auto &path : {left_path, right_path, empty_left_path, empty_right_path, xy_path})
            std::filesystem::remove(path, ignored);
        return 0;
    } catch (const std::exception &error) {
        std::error_code ignored;
        for (const auto &path : {left_path, right_path, empty_left_path, empty_right_path, xy_path})
            std::filesystem::remove(path, ignored);
        std::cerr << "failure: " << error.what() << '\n';
        return 3;
    }
}
