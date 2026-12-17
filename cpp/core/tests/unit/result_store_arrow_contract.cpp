#include "streamfind/data_proxy_output_sink.hpp"
#include "streamfind/data_proxy_protocol.hpp"
#include "streamfind/result_table_schema.hpp"
#include "streamfind/service/result_store.hpp"
#include "../support/arrow_batch_fixture.hpp"

#include <cstdint>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <arrow/api.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static std::intptr_t duplicate_native_handle(std::intptr_t source) {
#ifdef _WIN32
    HANDLE duplicate = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(source),
            GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
        throw std::runtime_error("could not duplicate published result reader handle");
    return reinterpret_cast<std::intptr_t>(duplicate);
#else
    const auto duplicate = dup(static_cast<int>(source));
    if (duplicate < 0) throw std::runtime_error("could not duplicate published result reader handle");
    return duplicate;
#endif
}

static void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

static std::uint64_t test_process_id() {
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

static std::uint64_t test_run_id() {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    return test_process_id() ^ static_cast<std::uint64_t>(ticks);
}

static void write_lease_bytes(streamfind::service::ResultLease &lease,
                              const std::string &payload) {
#ifdef _WIN32
    DWORD written = 0;
    if (!WriteFile(reinterpret_cast<HANDLE>(lease.writer->native_handle()),
                   payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
        written != payload.size())
        throw std::runtime_error("could not write lifecycle fixture payload");
#else
    const auto written = ::write(static_cast<int>(lease.writer->native_handle()),
                                 payload.data(), payload.size());
    if (written != static_cast<ssize_t>(payload.size()))
        throw std::runtime_error("could not write lifecycle fixture payload");
#endif
}

static std::string publish_small_table(streamfind::service::ResultStore &store,
                                       const std::string &run_id,
                                       const std::string &result_id) {
    std::unordered_map<std::string, streamfind::service::ResultLease> leases;
    streamfind::DataProxyOutputSink sink(
        [&store, &leases](const streamfind::data_proxy::Envelope &request) {
            const auto method = request.payload.value("method", std::string{});
            if (method == "allocate_result") {
                auto lease = store.allocate(request.payload.value("run_id", std::string{}),
                                            request.payload.value("result_id", std::string{}),
                                            request.payload.value("format", std::string{}),
                                            request.payload.value("extension", std::string{"arrow"}));
                const auto key = lease.run_id + ":" + lease.result_id;
                const auto result_id = lease.result_id;
                leases.emplace(key, std::move(lease));
                return streamfind::data_proxy::response(
                    request, {{"lease_id", key}, {"result_id", result_id}}).to_json();
            }
            const auto found = leases.find(request.lease_id);
            if (found == leases.end()) throw std::runtime_error("unknown concurrent result lease");
            if (method == "publish_result") {
                const auto result = store.publish(found->second,
                    request.payload.value("metadata", streamfind::Json::object()));
                leases.erase(found);
                return streamfind::data_proxy::response(request, result).to_json();
            }
            throw std::runtime_error("unexpected concurrent result method");
        },
        "concurrent-session", run_id, "concurrent-operation", "concurrent-worker",
        streamfind::Json::object(), [&leases]() -> std::intptr_t {
            if (leases.empty()) throw std::runtime_error("concurrent writer lease was not allocated");
            const auto source = leases.begin()->second.writer->native_handle();
#ifdef _WIN32
            HANDLE duplicate = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(source),
                    GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
                throw std::runtime_error("could not duplicate concurrent writer handle");
            return reinterpret_cast<std::intptr_t>(duplicate);
#else
            const auto duplicate = dup(static_cast<int>(source));
            if (duplicate < 0) throw std::runtime_error("could not duplicate concurrent writer handle");
            return duplicate;
#endif
        });
    const auto output = sink.begin({
        {"contract_id", "concurrentTable"}, {"kind", "table"},
        {"format", "arrow-ipc-file"}, {"extension", "arrow"},
        {"media_type", "application/vnd.apache.arrow.file"},
        {"schema", {{{"name", "result_id"}, {"type", "string"}},
                    {{"name", "value"}, {"type", "integer"}}}}});
    const auto output_handle = output.at("output_handle").get<std::string>();
    sink.write_table_batch(output_handle, 0, streamfind::test::arrow_batch_fixture(
        {{{"name", "result_id"}, {"type", "string"}}, {{"name", "value"}, {"type", "integer"}}},
        {{{"result_id", result_id}, {"value", 42}}, {{"result_id", result_id}, {"value", 43}}}));
    return sink.finish(output_handle).at("result_id").get<std::string>();
}

int main() {
    const std::filesystem::path database =
        std::filesystem::path(STREAMFIND_TEST_REPO_ROOT) /
        "tmp" / "projects" /
        ("result-store-arrow-contract-" + std::to_string(test_run_id()) + ".sf") /
        "project.duckdb";
    try {
        streamfind::service::ResultStore store(database);
        require(store.initialize().status == streamfind::service::ResultStoreStatus::ready,
                "result store did not initialize");

        const auto publish_typed_array = [&](const std::string &result_id,
                                             const streamfind::Json &payload,
                                             const streamfind::Json &artifact) {
            auto lease = store.allocate("typed-array-run", result_id, "json", "json");
            write_lease_bytes(lease, payload.dump());
            return store.publish(lease, {{"kind", "json"}, {"format", "json"},
                                         {"artifact", artifact}});
        };
        const auto scalar_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "scalar"},
            {"element_type", "float64"}, {"nullable", false}};
        auto scalar_lease = store.allocate("typed-value-run", "typed-scalar", "json", "json");
        write_lease_bytes(scalar_lease, "42.5");
        const auto scalar_result = store.publish(scalar_lease,
            {{"kind", "json"}, {"format", "json"}, {"artifact", scalar_artifact}});
        require(store.describe_result("typed-scalar").at("artifact") == scalar_artifact &&
                    scalar_result.at("artifact") == scalar_artifact,
                "typed scalar artifact descriptor did not survive result-store round-trip");

        auto inventory_scalar_lease = store.allocate(
            "typed-value-run", "typed-scalar-inventory", "json", "json");
        write_lease_bytes(inventory_scalar_lease, "7");
        store.publish(inventory_scalar_lease,
            {{"kind", "json"}, {"format", "json"}, {"artifact", scalar_artifact}});
        const auto inventory_manifest_path =
            store.root() / "results" / "typed-scalar-inventory" / "manifest.json";
        streamfind::Json inventory_manifest;
        {
            std::ifstream input(inventory_manifest_path, std::ios::binary);
            input >> inventory_manifest;
        }
        const auto inventory_payload_path =
            store.root() / inventory_manifest.at("payload").get<std::string>();
        {
            std::ofstream output(inventory_payload_path, std::ios::binary | std::ios::trunc);
            output << "x";
        }
        bool inventory_contains_unparsed_payload = false;
        for (const auto &descriptor : store.published_results())
            if (descriptor.value("result_id", std::string{}) == "typed-scalar-inventory")
                inventory_contains_unparsed_payload = true;
        require(inventory_contains_unparsed_payload,
                "result inventory parsed payload contents instead of returning manifest metadata");
        bool explicit_description_rejected_invalid_payload = false;
        try { (void)store.describe_result("typed-scalar-inventory"); }
        catch (const std::exception &) { explicit_description_rejected_invalid_payload = true; }
        require(explicit_description_rejected_invalid_payload,
                "explicit result description did not validate the selected typed payload");
        store.remove_published_results({"typed-scalar-inventory"});

        const auto record_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "record"}, {"nullable", false},
            {"fields", {{{"name", "series_id"}, {"element_type", "string"},
                          {"required", true}, {"nullable", false}},
                         {{"name", "weight"}, {"element_type", "float64"},
                          {"required", false}, {"nullable", true}}}}};
        auto record_lease = store.allocate("typed-value-run", "typed-record", "json", "json");
        write_lease_bytes(record_lease, R"({"series_id":"sample-a","weight":1.25})");
        store.publish(record_lease,
            {{"kind", "json"}, {"format", "json"}, {"artifact", record_artifact}});
        const auto key_array_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "array"}, {"element_type", "string"}, {"dimensions", {3}},
            {"axes", {{{"id", "item"}}}}, {"element_nullable", false}, {"layout", "row_major"}};
        const auto coordinate_array_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "array"}, {"element_type", "float64"}, {"dimensions", {2}},
            {"axes", {{{"id", "item"}}}}, {"element_nullable", false}, {"layout", "row_major"},
            {"meaning", "signal response (mAU)"}};
        publish_typed_array("typed-array-keys", {"sample-a", "sample-b", "sample-c"}, key_array_artifact);
        publish_typed_array("typed-array-coordinates", {0.0, 0.5}, coordinate_array_artifact);
        auto combined_artifact = key_array_artifact;
        combined_artifact["dimensions"] = {6};
        auto combined_array = store.allocate("typed-array-run", "combined-array", "array-segments", "json");
        const streamfind::Json array_segments = {"typed-array-keys", "typed-array-keys"};
        write_lease_bytes(combined_array, array_segments.dump());
        store.publish(combined_array, {{"kind", "json"}, {"format", "array-segments"},
                                      {"artifact", combined_artifact}, {"segments", array_segments}});
        require(store.read_json_payload("combined-array") ==
                    streamfind::Json({"sample-a", "sample-b", "sample-c", "sample-a", "sample-b", "sample-c"}),
                "segmented array did not preserve ordered values");
        bool rejected_shared_deletion = false;
        try { store.remove_published_results({"typed-array-keys"}); }
        catch (const std::invalid_argument &) { rejected_shared_deletion = true; }
        require(rejected_shared_deletion, "result store allowed deletion of a referenced array");
        const auto first_segment = publish_small_table(store, "segment-run", "segment-table");
        const auto table_schema = store.describe_result(first_segment).at("schema");
        const streamfind::Json table_segments = {first_segment, first_segment};
        auto combined_table = store.allocate("segment-run", "combined-table", "table-segments", "json");
        write_lease_bytes(combined_table, table_segments.dump());
        store.publish(combined_table, {{"kind", "table"}, {"format", "table-segments"},
                                      {"schema", table_schema}, {"row_count", 4}, {"segments", table_segments}});
        require(store.read_arrow_ipc_batch("combined-table", 1, 2).at("rows").size() == 2 &&
                    store.read_arrow_ipc_rows("combined-table", {3, 0, 2}).at(0).at("value") == 43 &&
                    store.read_arrow_ipc_rows("combined-table", {3, 0, 2}).at(1).at("value") == 42,
                "segmented table did not preserve row order across segments");
        streamfind::data_proxy::ArrowFileBatchReader segmented_reader(
            "combined-table",
            [&store](const std::string &id) { return store.describe_result(id); },
            [&store](const std::string &id) {
                const auto handle = store.open_published_result(id);
                return duplicate_native_handle(handle->native_handle());
            });
        std::vector<std::int64_t> segment_values;
        for (std::uint64_t offset = 0;;) {
            const auto page = segmented_reader.read_typed(offset, 2, {"value"});
            if (!page) break;
            const auto values = std::static_pointer_cast<arrow::Int64Array>(page->column(0));
            for (std::int64_t row = 0; row < page->num_rows(); ++row)
                segment_values.push_back(values->Value(row));
            offset += static_cast<std::uint64_t>(page->num_rows());
        }
        require(segment_values == std::vector<std::int64_t>({42, 43, 42, 43}),
                "segmented Arrow reader did not preserve repeated table segments");
        // Repeated appends retain only references to earlier immutable results.
        // Check a chain as well as a single append, including its logical size.
        std::string accumulated_table = first_segment;
        std::string accumulated_array = "typed-array-keys";
        const auto initial_table_size = store.describe_result(first_segment).at("payload_size").get<std::uint64_t>();
        const auto initial_array_size = store.describe_result(accumulated_array).at("payload_size").get<std::uint64_t>();
        for (std::uint64_t iteration = 1; iteration <= 12; ++iteration) {
            const auto table_id = "table-chain-" + std::to_string(iteration);
            const streamfind::Json table_parts = {accumulated_table, first_segment};
            auto table_lease = store.allocate("segment-run", table_id, "table-segments", "json");
            write_lease_bytes(table_lease, table_parts.dump());
            const auto table_manifest = store.publish(table_lease, {{"kind", "table"},
                {"schema", table_schema}, {"row_count", 2 * (iteration + 1)}, {"segments", table_parts}});
            require(table_manifest.at("logical_payload_size") == initial_table_size * (iteration + 1),
                    "table append did not preserve logical size");
            accumulated_table = table_id;

            const auto array_id = "array-chain-" + std::to_string(iteration);
            const streamfind::Json array_parts = {accumulated_array, "typed-array-keys"};
            auto artifact = key_array_artifact;
            artifact["dimensions"] = {3 * (iteration + 1)};
            auto array_lease = store.allocate("typed-array-run", array_id, "array-segments", "json");
            write_lease_bytes(array_lease, array_parts.dump());
            const auto array_manifest = store.publish(array_lease, {{"kind", "json"},
                {"artifact", artifact}, {"segments", array_parts}});
            require(array_manifest.at("logical_payload_size") == initial_array_size * (iteration + 1),
                    "array append did not preserve logical size");
            accumulated_array = array_id;
        }
        require(store.read_arrow_ipc_rows(accumulated_table, {25, 0}).at(0).at("value") == 43 &&
                    store.read_json_payload(accumulated_array).size() == 39,
                "nested append results were not readable");
        bool rejected_table_deletion = false;
        try { store.remove_published_results({first_segment}); }
        catch (const std::invalid_argument &) { rejected_table_deletion = true; }
        require(rejected_table_deletion, "result store allowed deletion of a referenced table");
        const auto matrix_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "array"}, {"element_type", "float64"}, {"dimensions", {3, 2}},
            {"axes", {{{"id", "series"}, {"keys_result_id", "typed-array-keys"}},
                      {{"id", "point"}, {"coordinates_result_id", "typed-array-coordinates"}}}},
            {"element_nullable", false}, {"layout", "row_major"}};
        publish_typed_array("typed-array-matrix", {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}, matrix_artifact);
        require(store.describe_result("typed-array-matrix").at("artifact") == matrix_artifact,
                "typed array artifact descriptor did not survive result-store round-trip");

        const auto invalid_array_is_rejected = [&](const std::string &result_id,
                                                   const streamfind::Json &payload,
                                                   const streamfind::Json &artifact) {
            auto lease = store.allocate("typed-array-run", result_id, "json", "json");
            write_lease_bytes(lease, payload.dump());
            bool rejected = false;
            try {
                static_cast<void>(store.publish(lease, {{"kind", "json"}, {"format", "json"},
                                                        {"artifact", artifact}}));
            } catch (const std::exception &) {
                rejected = true;
            }
            store.abort(lease);
            return rejected;
        };
        auto wrong_rank_artifact = matrix_artifact;
        wrong_rank_artifact["axes"].erase(1);
        auto wrong_reference_length = matrix_artifact;
        wrong_reference_length["dimensions"][0] = 4;
        if (!invalid_array_is_rejected("typed-array-wrong-rank", {1.0, 2.0, 3.0, 4.0},
                                        wrong_rank_artifact) ||
            !invalid_array_is_rejected("typed-array-wrong-reference", {1.0, 2.0, 3.0, 4.0, 5.0, 6.0,
                                                                           7.0, 8.0},
                                        wrong_reference_length) ||
            !invalid_array_is_rejected("typed-array-wrong-type", {1.0, "bad"},
                {{"schema_version", 1}, {"shape", "array"}, {"element_type", "float64"}, {"dimensions", {2}},
                 {"axes", {{{"id", "item"}}}}, {"element_nullable", false}, {"layout", "row_major"}}) ||
            !invalid_array_is_rejected("typed-array-overflow", streamfind::Json::array(),
                {{"schema_version", 1}, {"shape", "array"}, {"element_type", "float64"},
                 {"dimensions", {std::numeric_limits<std::uint64_t>::max(), 2}},
                 {"axes", {{{"id", "rows"}}, {{"id", "columns"}}}},
                 {"element_nullable", false}, {"layout", "row_major"}})) {
            throw std::runtime_error("result store accepted an invalid typed array artifact descriptor");
        }
        if (!invalid_array_is_rejected("typed-record-missing-required", {{"weight", 1.0}}, record_artifact) ||
            !invalid_array_is_rejected("typed-record-unknown-field",
                {{"series_id", "sample-a"}, {"extra", true}}, record_artifact) ||
            !invalid_array_is_rejected("typed-scalar-wrong-type", "not-a-number", scalar_artifact))
            throw std::runtime_error("result store accepted an invalid typed scalar or record artifact payload");

        const auto workflow_annotations = streamfind::Json{
            {"version", 1},
            {"bindings", streamfind::Json::array({streamfind::Json{
                {"selector", streamfind::Json{{"node_id", 1}, {"port", "table"}, {"column", "count"}}},
                {"meaning", streamfind::Json{{"id", "local:count"}, {"label", "Count"}}},
                {"source", "workflow_author"}, {"usage", "descriptive"}}})}};
        const auto workflow_snapshot = streamfind::Json{
            {"metadata", streamfind::Json{{"name", "Annotated output"},
                {"description", "Output annotation check."}, {"schema_version", 3},
                {"workflow_id", "annotated-output"}, {"version", 4},
                {"definition_revision", 7}, {"workflow_annotations", workflow_annotations}}},
            {"operations", streamfind::Json::array({streamfind::Json{
                {"id", 1}, {"operation", "test.output"},
                {"parameters", streamfind::Json::object()}}})},
            {"connections", streamfind::Json::array()}};
        std::unordered_map<std::string, streamfind::service::ResultLease> leases;
        streamfind::DataProxyOutputSink sink(
            [&store, &leases](const streamfind::data_proxy::Envelope &request) {
                const auto method = request.payload.value("method", std::string{});
                if (method == "allocate_result") {
                    const auto result_id = request.payload.value("result_id", std::string{});
                    const auto run_id = request.payload.value("run_id", std::string{});
                    const auto format = request.payload.value("format", std::string{});
                    const auto extension = request.payload.value("extension", std::string{"arrow"});
                    auto lease = store.allocate(run_id, result_id, format, extension);
                    const auto lease_id = lease.run_id + ":" + lease.result_id;
                    leases.emplace(lease_id, std::move(lease));
                    return streamfind::data_proxy::response(
                        request, {{"lease_id", lease_id}, {"result_id", result_id}}).to_json();
                }
                if (request.lease_id.empty() || !leases.contains(request.lease_id))
                    throw std::runtime_error("service test received an unknown result lease");
                auto &lease = leases.at(request.lease_id);
                if (method == "publish_result") {
                    auto result = store.publish(lease, request.payload.value("metadata", streamfind::Json::object()));
                    leases.erase(request.lease_id);
                    return streamfind::data_proxy::response(request, std::move(result)).to_json();
                }
                if (method == "abort_result") {
                    store.abort(lease);
                    leases.erase(request.lease_id);
                    return streamfind::data_proxy::response(request, {{"state", "aborted"}}).to_json();
                }
                throw std::runtime_error("service test received an unsupported result method");
            },
            "session-1", "run-1", "operation-1", "1", streamfind::Json::object(),
            [&leases]() -> std::intptr_t {
                if (leases.empty()) throw std::runtime_error("output lease was not allocated before handle request");
                const auto source = leases.begin()->second.writer->native_handle();
#ifdef _WIN32
                HANDLE duplicate = nullptr;
                if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(source),
                    GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
                    throw std::runtime_error("could not duplicate test result writer");
                return reinterpret_cast<std::intptr_t>(duplicate);
#else
                const auto duplicate = dup(static_cast<int>(source));
                if (duplicate < 0) throw std::runtime_error("could not duplicate test result writer");
                return duplicate;
#endif
            }, workflow_snapshot);

        const auto handle = sink.begin({
            {"contract_id", "table"}, {"kind", "table"},
            {"output_port", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"navigation_columns", {"label", "count"}},
            {"schema", {{{"name", "count"}, {"type", "integer"}},
                        {{"name", "enabled"}, {"type", "boolean"}},
                        {{"name", "label"}, {"type", "string"}},
                        {{"name", "trace"}, {"type", "array"}, {"items", {{"type", "number"}}}}}}});
        const auto output_handle = handle.at("output_handle").get<std::string>();
        const streamfind::Json fixture_schema = streamfind::Json::array({
            {{"name", "count"}, {"type", "integer"}},
            {{"name", "enabled"}, {"type", "boolean"}},
            {{"name", "label"}, {"type", "string"}},
            {{"name", "trace"}, {"type", "array"}, {"items", {{"type", "number"}}}}});
        sink.write_table_batch(output_handle, 0, streamfind::test::arrow_batch_fixture(fixture_schema,
            {{{"count", 7}, {"enabled", true}, {"label", "first"}, {"trace", {1.25, 2.5, 3.75}}}}));
        sink.write_table_batch(output_handle, 1, streamfind::test::arrow_batch_fixture(fixture_schema,
            {{{"count", nullptr}, {"enabled", false}, {"label", "second"}, {"trace", nullptr}}}));
        const auto table_artifact = streamfind::Json{
            {"schema_version", 1}, {"shape", "table"}, {"schema", fixture_schema}};
        const auto published = sink.finish(output_handle, {
            {"cacheable", true}, {"computation_key", "key-1"}, {"artifact", table_artifact}});
        const auto result_id = published.at("result_id").get<std::string>();
        const auto descriptor = store.describe_result(result_id);
        require(descriptor.at("format") == "arrow-ipc-file", "published format was not preserved");
        require(descriptor.at("artifact") == table_artifact,
                "typed table artifact descriptor did not survive result-store round-trip");
        require(descriptor.at("effective_annotations").value("workflow_id", std::string{}) == "annotated-output" &&
                    descriptor.at("effective_annotations").value("workflow_version", 0) == 4 &&
                    descriptor.at("effective_annotations").value("definition_revision", 0) == 7 &&
                    descriptor.at("effective_annotations").at("bindings").size() == 1,
                "published result omitted effective workflow annotations or their source revision");
        const auto batch = store.read_arrow_ipc_batch(result_id, 0, 10);
        const auto rows = batch.at("rows");
        require(rows.size() == 2, "published Arrow result returned the wrong row count");
        require(rows.at(0).at("count") == 7 && rows.at(0).at("enabled") == true &&
                    rows.at(1).at("count").is_null() && rows.at(1).at("enabled") == false,
                "published Arrow result changed typed values");
        const auto native_numeric = store.scan_arrow_scalar_filters(
            result_id, {{{"column", "count"}, {"operator", "between"}, {"min", 6}, {"max", 8}}}, 0, 4);
        require(native_numeric.value("total_rows", 0) == 1 &&
                    native_numeric.at("offsets") == streamfind::Json::array({0}),
                "Arrow-native numeric range filter returned incorrect row offsets");
        const auto native_string = store.scan_arrow_scalar_filters(
            result_id, {{{"column", "label"}, {"operator", "eq"}, {"value", "second"}}}, 0, 4);
        require(native_string.value("total_rows", 0) == 1 &&
                    native_string.at("offsets") == streamfind::Json::array({1}),
                "Arrow-native string equality filter returned incorrect row offsets");
        const auto native_null = store.scan_arrow_scalar_filters(
            result_id, {{{"column", "count"}, {"operator", "is_null"}}}, 0, 4);
        require(native_null.value("total_rows", 0) == 1 &&
                    native_null.at("offsets") == streamfind::Json::array({1}),
                "Arrow-native null filter returned incorrect row offsets");
        require(store.find_cached_results("key-1").size() == 1,
                "published Arrow result was not available to cache lookup");
        require(store.clear_cache() == 1,
                "result-cache clear did not invalidate the reusable manifest");
        require(store.find_cached_results("key-1").empty(),
                "result-cache clear left a published result reusable");
        require(store.describe_result(result_id).value("state", std::string{}) == "published" &&
                    store.read_arrow_ipc_batch(result_id, 0, 10).at("rows").size() == 2,
                "result-cache clear removed or damaged a published payload");
        const streamfind::Json expected_range_statistics = {
            {{"min", 7}, {"max", 7}}, {{"min", nullptr}, {"max", nullptr}}};
        store.write_range_statistics(result_id, "count", expected_range_statistics);
        require(store.read_range_statistics(result_id, "count") == expected_range_statistics,
                "persisted numeric range statistics did not round-trip");
        auto owned_input = store.open_published_result(result_id);
        streamfind::data_proxy::ArrowFileBatchReader input_reader(
            duplicate_native_handle(owned_input->native_handle()));
        const auto first_page = input_reader.read_typed(0, 1, {"count", "label", "trace"});
        const auto second_page = input_reader.read_typed(1, 1, {"count", "label", "trace"});
        require(first_page && second_page && first_page->num_rows() == 1 && second_page->num_rows() == 1,
                "handle-backed Arrow reader did not return sequential projected batches");
        const auto first_trace = std::static_pointer_cast<arrow::ListArray>(first_page->column(2));
        const auto first_trace_values = std::static_pointer_cast<arrow::DoubleArray>(first_trace->values());
        require(std::static_pointer_cast<arrow::Int64Array>(first_page->column(0))->Value(0) == 7 &&
                    second_page->column(0)->IsNull(0) &&
                    std::static_pointer_cast<arrow::StringArray>(second_page->column(1))->GetString(0) == "second" &&
                    first_trace->value_length(0) == 3 && first_trace_values->Value(0) == 1.25 &&
                    first_trace_values->Value(1) == 2.5 && first_trace_values->Value(2) == 3.75 &&
                    second_page->column(2)->IsNull(0),
                "handle-backed Arrow reader did not preserve projected typed values");

        const auto empty_handle = sink.begin({
            {"contract_id", "emptyTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", {{{"name", "count"}, {"type", "integer"}}}}});
        const auto empty_published = sink.finish(
            empty_handle.at("output_handle").get<std::string>(), streamfind::Json::object());
        const auto empty_id = empty_published.at("result_id").get<std::string>();
        const auto empty_descriptor = store.describe_result(empty_id);
        require(empty_descriptor.at("row_count") == 0 &&
                    empty_descriptor.at("schema").size() == 1,
                "empty Arrow table did not preserve its schema and zero row count");
        auto empty_input = store.open_published_result(empty_id);
        streamfind::data_proxy::ArrowFileBatchReader empty_reader(
            duplicate_native_handle(empty_input->native_handle()));
        require(!empty_reader.read_typed(0, 4, {"count"}),
                "empty Arrow table returned rows");

        constexpr std::int64_t large_row_count = 16384;
        const streamfind::Json large_schema = streamfind::Json::array({
            {{"name", "row"}, {"type", "integer"}}});
        streamfind::Json large_rows = streamfind::Json::array();
        for (std::int64_t row = 0; row < large_row_count; ++row)
            large_rows.push_back({{"row", row}});
        const auto large_handle = sink.begin({
            {"contract_id", "largeReadBoundaryTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", large_schema}});
        const auto large_output = large_handle.at("output_handle").get<std::string>();
        sink.write_table_batch(large_output, 0,
            streamfind::test::arrow_batch_fixture(large_schema, large_rows));
        sink.write_table_batch(large_output, 1,
            streamfind::test::arrow_batch_fixture(large_schema, {{{"row", large_row_count}}}));
        const auto large_result = sink.finish(large_output).at("result_id").get<std::string>();
        require(store.describe_result(large_result).value("row_count", 0) == large_row_count + 1,
                "large Arrow boundary fixture published the wrong row count");
        auto large_input = store.open_published_result(large_result);
        streamfind::data_proxy::ArrowFileBatchReader large_reader(
            duplicate_native_handle(large_input->native_handle()));
        const auto row_zero = large_reader.read_typed(0, 1, {"row"});
        const auto through_4094 = large_reader.read_typed(1, 4094, {"row"});
        const auto row_4095 = large_reader.read_typed(4095, 1, {"row"});
        const auto through_16383 = large_reader.read_typed(4096, 12288, {"row"});
        const auto sentinel = large_reader.read_typed(large_row_count, 1, {"row"});
        const auto end_of_file = large_reader.read_typed(large_row_count + 1, 1, {"row"});
        require(row_zero && row_zero->num_rows() == 1 &&
                    std::static_pointer_cast<arrow::Int64Array>(row_zero->column(0))->Value(0) == 0 &&
                    through_4094 && through_4094->num_rows() == 4094 &&
                    row_4095 && row_4095->num_rows() == 1 &&
                    std::static_pointer_cast<arrow::Int64Array>(row_4095->column(0))->Value(0) == 4095 &&
                    through_16383 && through_16383->num_rows() == 12288 &&
                    std::static_pointer_cast<arrow::Int64Array>(through_16383->column(0))->Value(0) == 4096 &&
                    std::static_pointer_cast<arrow::Int64Array>(through_16383->column(0))->Value(12287) == 16383 &&
                    sentinel && sentinel->num_rows() == 1 &&
                    std::static_pointer_cast<arrow::Int64Array>(sentinel->column(0))->Value(0) == large_row_count &&
                    !end_of_file,
                "handle-backed Arrow reads truncated data at a batch-size boundary or lost the final sentinel row");

        const auto bounded_handle = sink.begin({
            {"contract_id", "boundedTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"navigation_columns", {"count"}},
            {"schema", {{{"name", "payload"}, {"type", "string"}},
                        {{"name", "count"}, {"type", "integer"}}}}});
        const auto bounded_output = bounded_handle.at("output_handle").get<std::string>();
        // Emit separate bounded Arrow batches as expected from typed producers.
        const std::string large_value(1536 * 1024, '\x01');
        const streamfind::Json bounded_schema = streamfind::Json::array({
            {{"name", "payload"}, {"type", "string"}},
            {{"name", "count"}, {"type", "integer"}}});
        sink.write_table_batch(bounded_output, 0, streamfind::test::arrow_batch_fixture(bounded_schema,
            {{{"payload", large_value}, {"count", 1}}}));
        sink.write_table_batch(bounded_output, 1, streamfind::test::arrow_batch_fixture(bounded_schema,
            {{{"payload", large_value}, {"count", 2}}}));
        const auto bounded_published = sink.finish(bounded_output, streamfind::Json::object());
        const auto bounded_id = bounded_published.at("result_id").get<std::string>();
        const auto bounded_manifest = store.describe_result(bounded_id);
        require(bounded_manifest.value("batch_row_counts", streamfind::Json::array()).size() == 2,
                "large encoded Arrow output was not split to the byte budget");
        const auto bounded_page = store.read_arrow_ipc_batch(bounded_id, 1, 1, {"payload"});
        const auto returned_size = bounded_page.at("rows").empty() ? 0 :
            bounded_page.at("rows").front().at("payload").get<std::string>().size();
        require(bounded_page.at("rows").size() == 1 && returned_size == large_value.size(),
                ("byte-bounded output changed a large row value (rows=" +
                 std::to_string(bounded_page.at("rows").size()) + ", bytes=" +
                 std::to_string(returned_size) + ")").c_str());

        const auto oversized_handle = sink.begin({
            {"contract_id", "oversizedRowTable"}, {"output_port", "features_table"},
            {"kind", "table"}, {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", {{{"name", "feature"}, {"type", "string"}},
                        {{"name", "analysis"}, {"type", "string"}},
                        {{"name", "trace"}, {"type", "string"}}}}});
        const auto oversized_output = oversized_handle.at("output_handle").get<std::string>();
        const std::string oversized_trace(9 * 1024 * 1024, 'x');
        const streamfind::Json oversized_schema = streamfind::Json::array({
            {{"name", "feature"}, {"type", "string"}},
            {{"name", "analysis"}, {"type", "string"}},
            {{"name", "trace"}, {"type", "string"}}});
        sink.write_table_batch(oversized_output, 0, streamfind::test::arrow_batch_fixture(oversized_schema,
            {{{"feature", "feature-17"}, {"analysis", "analysis-2"}, {"trace", oversized_trace}}}));
        const auto oversized_published = sink.finish(oversized_output, streamfind::Json::object());
        const auto oversized_manifest = store.describe_result(
            oversized_published.at("result_id").get<std::string>());
        require(oversized_manifest.value("output_port", std::string{}) == "features_table" &&
                    oversized_manifest.value("producer_instance", std::string{}) == "1",
                "typed Arrow batch publication did not preserve producer metadata");

        store.write_range_statistics(bounded_id, "count", {
            {{"min", 1}, {"max", 1}}, {{"min", 2}, {"max", 2}}});
        const auto pruned = store.scan_arrow_scalar_filters(
            bounded_id, {{{"column", "count"}, {"operator", "eq"}, {"value", 2}}}, 0, 4);
        require(pruned.value("total_rows", 0) == 1 &&
                    pruned.at("offsets") == streamfind::Json::array({1}) &&
                    pruned.value("batches_skipped", 0) == 1,
                "persisted range statistics did not skip a nonmatching Arrow batch");

        const auto typed_handle = sink.begin({
            {"contract_id", "typedTraceTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", {{{"name", "trace"}, {"type", "array"},
                         {"items", {{"type", "number"}}}}}}});
        const auto typed_output = typed_handle.at("output_handle").get<std::string>();
        sink.write_table_batch(typed_output, 0, streamfind::test::arrow_batch_fixture(
            {{{"name", "trace"}, {"type", "array"}}},
            {{{"trace", {1.25, 2.5}}}, {{"trace", streamfind::Json::array()}}, {{"trace", nullptr}}}));
        const auto typed_published = sink.finish(typed_output, streamfind::Json::object());
        const auto typed_id = typed_published.at("result_id").get<std::string>();
        const auto typed_rows = store.read_arrow_ipc_batch(typed_id, 0, 4, {"trace"}).at("rows");
        require(typed_rows.size() == 3 && typed_rows.at(0).at("trace") == streamfind::Json({1.25, 2.5}) &&
                    typed_rows.at(1).at("trace").is_array() && typed_rows.at(1).at("trace").empty() &&
                    typed_rows.at(2).at("trace").is_null(),
                "published Arrow list did not preserve numeric values, empty lists, and nulls");

        const auto extended_schema = streamfind::Json::array({
            {{"name", "amount"}, {"type", "decimal"}, {"precision", 12}, {"scale", 3}},
            {{"name", "created"}, {"type", "timestamp"}},
            {{"name", "payload"}, {"type", "binary"}},
            {{"name", "indices"}, {"type", "array"}, {"items", {{"type", "integer"}}}}});
        const auto extended_handle = sink.begin({
            {"contract_id", "extendedTypesTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", extended_schema}});
        const auto extended_output = extended_handle.at("output_handle").get<std::string>();
        const auto decimal_type = arrow::decimal128(12, 3);
        arrow::Decimal128Builder decimal_builder(decimal_type, arrow::default_memory_pool());
        require(decimal_builder.Append(arrow::Decimal128(12345)).ok(), "decimal fixture append failed");
        std::shared_ptr<arrow::Array> decimal_array;
        require(decimal_builder.Finish(&decimal_array).ok(), "decimal fixture build failed");
        arrow::TimestampBuilder timestamp_builder(
            arrow::timestamp(arrow::TimeUnit::MICRO), arrow::default_memory_pool());
        constexpr std::int64_t timestamp_value = 1794921518123456;
        require(timestamp_builder.Append(timestamp_value).ok(), "timestamp fixture append failed");
        std::shared_ptr<arrow::Array> timestamp_array;
        require(timestamp_builder.Finish(&timestamp_array).ok(), "timestamp fixture build failed");
        arrow::BinaryBuilder binary_builder;
        const std::uint8_t binary_value[]{'A', 0, 'B'};
        require(binary_builder.Append(binary_value, sizeof(binary_value)).ok(), "binary fixture append failed");
        std::shared_ptr<arrow::Array> binary_array;
        require(binary_builder.Finish(&binary_array).ok(), "binary fixture build failed");
        auto integer_values = std::make_shared<arrow::Int64Builder>();
        arrow::ListBuilder integer_list_builder(arrow::default_memory_pool(), integer_values);
        require(integer_list_builder.Append().ok(), "integer-list fixture append failed");
        require(integer_values->Append(4).ok() && integer_values->Append(9).ok(),
                "integer-list values append failed");
        std::shared_ptr<arrow::Array> integer_list_array;
        require(integer_list_builder.Finish(&integer_list_array).ok(), "integer-list fixture build failed");
        const auto extended_arrow_schema = streamfind::result_table_arrow_schema(extended_schema);
        const auto extended_batch = arrow::RecordBatch::Make(
            extended_arrow_schema, 1,
            {decimal_array, timestamp_array, binary_array, integer_list_array});
        sink.write_table_batch(extended_output, 0, extended_batch);
        const auto extended_published = sink.finish(extended_output, streamfind::Json::object());
        const auto extended_id = extended_published.at("result_id").get<std::string>();
        auto extended_input = store.open_published_result(extended_id);
        streamfind::data_proxy::ArrowFileBatchReader extended_reader(
            duplicate_native_handle(extended_input->native_handle()));
        const auto extended_roundtrip = extended_reader.read_typed(0, 2);
        require(extended_roundtrip && extended_roundtrip->schema()->Equals(*extended_arrow_schema),
                "published Arrow table changed decimal, timestamp, binary, or integer-list schema");
        const auto roundtrip_amount = std::static_pointer_cast<arrow::Decimal128Array>(
            extended_roundtrip->column(0));
        const auto roundtrip_created = std::static_pointer_cast<arrow::TimestampArray>(
            extended_roundtrip->column(1));
        const auto roundtrip_payload = std::static_pointer_cast<arrow::BinaryArray>(
            extended_roundtrip->column(2));
        const auto roundtrip_indices = std::static_pointer_cast<arrow::ListArray>(
            extended_roundtrip->column(3));
        const auto roundtrip_index_values = std::static_pointer_cast<arrow::Int64Array>(
            roundtrip_indices->values());
        require(roundtrip_amount->FormatValue(0) == "12.345" &&
                    roundtrip_created->Value(0) == timestamp_value &&
                    roundtrip_payload->GetView(0) == std::string_view("A\0B", 3) &&
                    roundtrip_indices->value_length(0) == 2 &&
                    roundtrip_index_values->Value(roundtrip_indices->value_offset(0)) == 4 &&
                    roundtrip_index_values->Value(roundtrip_indices->value_offset(0) + 1) == 9,
                "published Arrow table changed extended typed values");

        // Exercise independent store operations concurrently: result publication,
        // projected reads of a stable result, and deletion of another result.
        std::atomic<bool> concurrent_start{false};
        std::atomic<bool> concurrent_failed{false};
        std::mutex concurrent_error_mutex;
        std::string concurrent_error;
        const auto record_concurrent_error = [&](const std::string &message) {
            concurrent_failed.store(true);
            std::lock_guard<std::mutex> lock(concurrent_error_mutex);
            if (concurrent_error.empty()) concurrent_error = message;
        };
        std::string concurrent_published_id;
        std::thread publisher([&] {
            while (!concurrent_start.load()) std::this_thread::yield();
            try {
                concurrent_published_id = publish_small_table(store, "concurrent-run", "concurrent-result");
            } catch (const std::exception &exception) {
                record_concurrent_error(exception.what());
            }
        });
        std::vector<std::thread> readers;
        for (int reader_index = 0; reader_index < 3; ++reader_index) {
            readers.emplace_back([&] {
                while (!concurrent_start.load()) std::this_thread::yield();
                try {
                    for (int read_index = 0; read_index < 20; ++read_index) {
                        const auto page = store.read_arrow_ipc_batch(result_id, 0, 2, {"label", "count"});
                        if (page.at("rows").size() != 2 || page.at("rows").at(0).at("label") != "first")
                            throw std::runtime_error("concurrent projected read returned inconsistent rows");
                    }
                } catch (const std::exception &exception) {
                    record_concurrent_error(exception.what());
                }
            });
        }
        std::thread deleter([&] {
            while (!concurrent_start.load()) std::this_thread::yield();
            try {
                store.remove_published_results({typed_id});
            } catch (const std::exception &exception) {
                record_concurrent_error(exception.what());
            }
        });
        concurrent_start.store(true);
        publisher.join();
        for (auto &reader : readers) reader.join();
        deleter.join();
        require(!concurrent_failed.load(), concurrent_error.empty()
                    ? "concurrent result-store operations failed"
                    : concurrent_error.c_str());
        require(!concurrent_published_id.empty() &&
                    store.read_arrow_ipc_batch(concurrent_published_id, 0, 1).at("rows").size() == 1,
                "concurrent publication was not readable after completion");
        bool deleted_result_hidden = false;
        try { (void)store.describe_result(typed_id); }
        catch (const std::exception &) { deleted_result_hidden = true; }
        require(deleted_result_hidden, "concurrent deletion left a published result visible");

        // An already-issued read handle is a snapshot capability: deleting the
        // registry path must not invalidate that reader halfway through a page
        // sequence on either platform.
        auto concurrent_read_handle = store.open_published_result(concurrent_published_id);
        streamfind::data_proxy::ArrowFileBatchReader concurrent_reader(
            duplicate_native_handle(concurrent_read_handle->native_handle()));
        std::atomic<bool> first_read_complete{false};
        std::atomic<bool> concurrent_delete_complete{false};
        std::thread held_reader([&] {
            try {
                const auto first = concurrent_reader.read_typed(0, 1, {"value"});
                if (!first || first->num_rows() != 1 ||
                    std::static_pointer_cast<arrow::Int64Array>(first->column(0))->Value(0) != 42)
                    throw std::runtime_error("held read handle returned an invalid first page");
                first_read_complete.store(true);
                while (!concurrent_delete_complete.load()) std::this_thread::yield();
                const auto after_delete = concurrent_reader.read_typed(1, 1, {"value"});
                if (!after_delete || after_delete->num_rows() != 1 ||
                    std::static_pointer_cast<arrow::Int64Array>(after_delete->column(0))->Value(0) != 43)
                    throw std::runtime_error("published-result deletion invalidated an open read handle");
            } catch (const std::exception &exception) {
                record_concurrent_error(exception.what());
                first_read_complete.store(true);
            }
        });
        std::thread concurrent_deleter([&] {
            while (!first_read_complete.load()) std::this_thread::yield();
            try { store.remove_published_results({concurrent_published_id}); }
            catch (const std::exception &exception) { record_concurrent_error(exception.what()); }
            concurrent_delete_complete.store(true);
        });
        held_reader.join();
        concurrent_deleter.join();
        require(!concurrent_failed.load(), concurrent_error.empty()
                    ? "same-result concurrent deletion/read failed"
                    : concurrent_error.c_str());
        bool concurrent_result_hidden = false;
        try { (void)store.describe_result(concurrent_published_id); }
        catch (const std::exception &) { concurrent_result_hidden = true; }
        require(concurrent_result_hidden, "concurrently deleted result remained discoverable");
        const auto concurrent_inspection = store.inspect();
        require(concurrent_inspection.status == streamfind::service::ResultStoreStatus::ready,
                "pending result deletion made the result store invalid");
        bool pending_result_listed = false;
        for (const auto &listed : store.published_results())
            if (listed.value("result_id", std::string{}) == concurrent_published_id)
                pending_result_listed = true;
        require(!pending_result_listed,
                "pending result deletion left the result in the published inventory");

        const auto failed_run_result = publish_small_table(
            store, "failed-operation-run", "failed-operation-result");
        require(!std::filesystem::exists(store.root() / "results" / concurrent_published_id),
                "deferred result cleanup did not finish after its reader closed");
        const auto successful_run_result = publish_small_table(
            store, "successful-operation-run", "successful-operation-result");
        require(store.remove_published_results_for_run("failed-operation-run") == 1,
                "failed worker run did not remove its published partial output");
        bool failed_run_output_hidden = false;
        try { (void)store.describe_result(failed_run_result); }
        catch (const std::exception &) { failed_run_output_hidden = true; }
        require(failed_run_output_hidden,
                "failed worker output remained visible after run-scoped cleanup");
        require(store.describe_result(successful_run_result).value("state", std::string{}) == "published",
                "run-scoped cleanup removed output from a different successful operation");

        const auto aborted_handle = sink.begin({
            {"contract_id", "abortedTable"}, {"kind", "table"},
            {"format", "arrow-ipc-file"}, {"extension", "arrow"},
            {"media_type", "application/vnd.apache.arrow.file"},
            {"schema", {{{"name", "count"}, {"type", "integer"}}}}});
        const auto aborted_output = aborted_handle.at("output_handle").get<std::string>();
        sink.write_table_batch(aborted_output, 0, streamfind::test::arrow_batch_fixture(
            {{{"name", "count"}, {"type", "integer"}}}, {{{"count", 99}}}));
        const auto aborted_result_id = aborted_handle.at("result_id").get<std::string>();
        sink.abort(aborted_output, "contract abort after a partial write");
        bool aborted_result_is_hidden = false;
        try {
            (void)store.describe_result(aborted_result_id);
        } catch (const std::exception &) {
            aborted_result_is_hidden = true;
        }
        require(aborted_result_is_hidden,
                "partially written aborted Arrow result became visible");

        // A worker can disappear after writing bytes but before requesting
        // publication. Reopening the project must not expose that partial
        // payload as a result; the surviving lease can be explicitly reaped.
        auto crashed_lease = store.allocate("crashed-run", "crashed-result", "binary", "bin");
        write_lease_bytes(crashed_lease, "partial worker output");
        crashed_lease.writer->close();
        crashed_lease.writer.reset();
        streamfind::service::ResultStore restarted_store(database);
        require(restarted_store.initialize().status ==
                    streamfind::service::ResultStoreStatus::ready,
                "result store did not recover after a worker interruption");
        bool crashed_result_hidden = false;
        try { (void)restarted_store.describe_result("crashed-result"); }
        catch (const std::exception &) { crashed_result_hidden = true; }
        require(crashed_result_hidden,
                "an unfinished worker payload became visible after service restart");
        require(std::filesystem::exists(crashed_lease.staging_payload),
                "restart removed non-empty staging data before recovery could inspect it");
        restarted_store.abort(crashed_lease);
        require(!std::filesystem::exists(crashed_lease.staging_directory),
                "recovered abandoned lease was not removed");

        // Race final publication against abort after the producer has closed
        // its handle. Exactly one terminal state may win; a partial result or
        // orphaned staging directory is never acceptable.
        auto racing_lease = store.allocate("race-run", "race-result", "binary", "bin");
        write_lease_bytes(racing_lease, "race payload");
        racing_lease.writer->close();
        racing_lease.writer.reset();
        std::atomic<bool> race_start{false};
        std::atomic<bool> race_published{false};
        std::thread racing_publisher([&] {
            while (!race_start.load()) std::this_thread::yield();
            try {
                (void)store.publish(racing_lease,
                    {{"kind", "binary"}, {"media_type", "application/octet-stream"}});
                race_published.store(true);
            } catch (const std::exception &) {}
        });
        std::thread aborter([&] {
            while (!race_start.load()) std::this_thread::yield();
            try { store.abort(racing_lease); }
            catch (const std::exception &) {}
        });
        race_start.store(true);
        racing_publisher.join();
        aborter.join();
        bool race_result_visible = false;
        try {
            const auto race_descriptor = store.describe_result("race-result");
            race_result_visible = race_descriptor.value("state", std::string{}) == "published";
        } catch (const std::exception &) {}
        require(race_result_visible == race_published.load(),
                "publish/abort race produced a result with inconsistent terminal state");
        if (!race_result_visible)
            require(!std::filesystem::exists(racing_lease.staging_directory),
                    "publish/abort race left an orphaned staging directory");

        store.remove_published_results({result_id});
        require(store.read_range_statistics(result_id, "count").is_null(),
                "result deletion left stale numeric range statistics");
        store.remove_published_results({bounded_id});
        require(store.read_range_statistics(bounded_id, "count").is_null(),
                "deleting a result left its range-statistics sidecar");
        return 0;
    } catch (...) {
        throw;
    }
}
