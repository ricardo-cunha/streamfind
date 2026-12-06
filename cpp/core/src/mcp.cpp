#include "streamfind/mcp.hpp"
#include "streamfind/api.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/version.hpp"
#include "streamfind/service_runtime_client.hpp"
#include "streamfind/project_layout.hpp"
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <limits>
#include <utility>

namespace streamfind::mcp {

const OperationRegistry &operations() {
    static const OperationRegistry registry;
    return registry;
}

namespace detail {
bool is_executable_operation(const Json &entry) {
    return entry.value("kind", "") == "operation" && entry.value("exposed", false) &&
           entry.value("executable", false);
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

std::int64_t next_workflow_operation_id(const Json &workflow) {
    std::int64_t maximum = 0;
    const auto operations = workflow.value("operations", Json::array());
    for (const auto &node : operations) {
        if (!node.is_object() || !node.contains("id")) continue;
        try {
            const auto &value = node.at("id");
            std::int64_t id = 0;
            if (value.is_number_integer()) id = value.get<std::int64_t>();
            else if (value.is_string()) {
                const auto text = value.get<std::string>();
                std::size_t consumed = 0;
                id = std::stoll(text, &consumed);
                if (consumed != text.size()) continue;
            } else continue;
            maximum = std::max(maximum, id);
        } catch (const std::exception &) {
            // Existing nonnumeric IDs do not participate in integer allocation.
        }
    }
    maximum = std::max(maximum, static_cast<std::int64_t>(operations.size()));
    if (maximum == std::numeric_limits<std::int64_t>::max())
        throw Error(ErrorCode::InvalidArgument, "workflow has no available integer operation id");
    return maximum + 1;
}

std::string requested_execution_mode(const Json &arguments) {
    if (!arguments.contains("execution_mode")) return "detailed";
    const auto &value = arguments.at("execution_mode");
    if (!value.is_string())
        throw Error(ErrorCode::InvalidArgument,
                    "execution_mode must be a string: detailed or pipeline");
    const auto mode = value.get<std::string>();
    if (mode != "detailed" && mode != "pipeline")
        throw Error(ErrorCode::InvalidArgument,
                    "execution_mode must be detailed or pipeline");
    return mode;
}

bool matches_search(const Json &entry, const std::string &search) {
    if (search.empty()) return true;
    const auto query = lower(search);
    for (const auto &field : {"canonical_id", "label", "module_id"}) {
        const auto value = lower(entry.value(field, ""));
        if (value.find(query) == std::string::npos) continue;
        if (query.size() >= 4) return true;
        std::string token;
        for (const char character : value + " ") {
            if (std::isalnum(static_cast<unsigned char>(character))) {
                token += character;
            } else {
                if (token == query) return true;
                token.clear();
            }
        }
    }
    return false;
}

Json operation_summary(const Json &entry) {
    return Json{{"canonical_id", entry.value("canonical_id", "")},
                {"label", entry.value("label", "")},
                {"plugin", entry.value("plugin", "")},
                {"module_id", entry.value("module_id", "")},
                {"definition", entry.value("definition", "")}};
}

Json tools() {
    // Only API commands become MCP tools. Plugin operations are queried with
    // get_operations/get_operation and invoked through run_operation. The
    // filtered durable execution records remain service-internal until an
    // explicit public contract is approved.
    const auto catalogue_tools = streamfind::catalogue::tools_json();
    Json result = catalogue_tools ? *catalogue_tools : Json::array();
    result.erase(std::remove_if(result.begin(), result.end(), [](const Json &entry) {
        const auto name = entry.value("name", std::string{});
        return name == "create_workflow_execution" || name == "get_execution" ||
               name == "list_executions";
    }), result.end());
    return result;
}
const char *command(const std::string &name) {
    const auto entries = streamfind::catalogue::entries_json();
    if (!entries) return nullptr;
    const auto available_tools = tools();
    const auto advertised = std::find_if(available_tools.begin(), available_tools.end(),
        [&name](const Json &tool) { return tool.value("name", std::string{}) == name; });
    if (advertised == available_tools.end()) return nullptr;
    const auto semantic_command = std::find_if(entries->begin(), entries->end(),
        [&name](const Json &entry) {
            return entry.value("kind", std::string{}) == "command" &&
                   entry.value("mcp", Json::object()).value("name", std::string{}) == name;
        });
    return semantic_command == entries->end() ? nullptr : name.c_str();
}

std::string interface_guidance() {
    return
        "streamfind is a workflow-centric data-processing framework. A project is a "
        "DuckDB-backed workspace with derived plugins, ontology-defined operations, immutable "
        "results, workflow revisions, and execution history. Build processing workflows "
        "as an acyclic graph of operation instances: each operation has a unique instance "
        "id, parameters, typed input/output ports, and an operation_success_signal. Connect "
        "output ports to input ports or compatible parameters explicitly with "
        "source_operation, source_port, target_operation, and target_port. Use the "
        "target_port form parameter:<parameter_name> when a preceding result should "
        "supply a dynamic parameter value; this is useful for selectors, branching, "
        "loops, thresholds, and other generic control/dataflow operations. The runtime "
        "merges that result payload into the target operation parameters and validates "
        "the resulting parameter object. Do not infer dependencies from operation order "
        "or create next-operation edges.\n\n"
        "Workflow metadata is descriptive and is edited independently with get_workflow_metadata/set_workflow_metadata; the setter preserves operations and connections and requires the current definition_revision. Project identity and capabilities are derived by describe; project-specific runtime settings belong in project configuration. Scheduler settings are edited with get_scheduler_settings/set_scheduler_settings, persisted in project.duckdb, and protected by configuration_revision. Scheduling is opt-in and disabled by default. The canonical scheduler_settings object is shared by the app, CLI, and MCP; it contains enabled, execution_mode, trigger, and optional retry_policy, with no schedules array or caller-supplied IDs. The scheduler decides when a workflow run starts; conditional and loop behavior belongs to workflow nodes. Use set_workflow only when changing the complete workflow definition. "
        "The MCP process does not start the service on launch. Call ensure_service when a service-dependent tool needs a running service; it reuses the healthy package-scoped service or starts one, unless STREAMFIND_SERVICE_ENDPOINT selects an endpoint, in which case it only checks that endpoint. Catalogue discovery tools can be used before the service is running. "
        "Use the published MCP tools as the only agent interface to the service: do not call streamfind HTTP endpoints directly and do not read project DuckDB databases, Arrow result files, or internal storage paths. "
        "Recommended agent workflow: call tools/list to discover callable MCP tools and "
        "schemas; create or describe a project; discover canonical operations with get_operations "
        "and inspect their full schemas with get_operation; call any standalone operation through "
        "run_operation using its ID and an arguments object matching that schema; use add_operation, "
        "update_operation, remove_operation, connect_operations, update_connection, and remove_connection "
        "to edit workflows incrementally. Incremental edits may leave required inputs temporarily "
        "unconnected; call validate_workflow when the graph is complete. Use set_workflow only for an "
        "intentional atomic replacement; its canonical shape is metadata, operations, connections, "
        "then schema/version fields, with the workflow name only in metadata.name. Call "
        "validate_workflow; call get_workflow to confirm the saved graph; call run_workflow; "
        "then use get_current_result_inventory to find the latest output and its published "
        "columns, or get_result_inventory for historical outputs. Pass its result_id to "
        "request_result with include_data=true and a small page of selected columns. "
        "Read results[0].data in structuredContent, or parse content[0].text once for the "
        "same object. See request_result for filters and pagination. Open saved visualizations "
        "in the streamfind web app for interactive exploration. Table outputs are identified "
        "by workflow revision, producer operation instance, and output contract. Use the result "
        "inventory rather than execution text as proof that an output is available to downstream "
        "operations. This operation-graph workflow is stateless at the MCP boundary: every "
        "project tool call carries project_path, and no connect or method session is needed.";
}

Json operation_result(const Json &value) {
    // MCP returns a bounded text/metadata fallback only. The persisted
    // visualization artifact remains the rich-rendering contract owned by the
    // streamfind web app; do not duplicate it in structuredContent or an MCP
    // Apps HTML resource.
    return {{"content", Json::array({{{"type", "text"}, {"text", value.dump()}}})}};
}

Json workflow_result(const Json &value) {
    return {{"content", Json::array({{{"type", "text"}, {"text", value.dump()}}})}};
}

Json result_data_response(Json results) {
    Json page{{"result_count", results.size()}, {"results", std::move(results)}};
    auto text = page.dump();
    return {{"content", Json::array({{{"type", "text"}, {"text", std::move(text)}}})},
            {"structuredContent", std::move(page)}};
}
Json tool_error(const std::exception &error) {
    Json result{{"isError", true},
                {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}};
    const auto *service_error = dynamic_cast<const service::ServiceHttpError *>(&error);
    if (service_error != nullptr) {
        const auto &body = service_error->response_body();
        Json details{{"http_status", service_error->status_code()},
                     {"message", error.what()}};
        for (const auto *field : {"code", "expected_revision", "current_revision"})
            if (body.is_object() && body.contains(field)) details[field] = body.at(field);
        result["structuredContent"] = std::move(details);
    }
    return result;
}

Json first_table_row(const Json &table) {
    if (!table.is_object() || !table.contains("columns") ||
        !table.at("columns").is_object())
        throw Error(ErrorCode::SchemaMismatch,
                    "shared command returned an invalid one-row table");
    Json row = Json::object();
    for (auto column = table.at("columns").begin();
         column != table.at("columns").end(); ++column) {
        if (!column.value().is_array() || column.value().empty()) continue;
        row[column.key()] = column.value().front();
    }
    return row;
}

Json workflow_metadata_value(const Json &table) {
    const auto row = first_table_row(table);
    if (!row.contains("metadata") || !row.at("metadata").is_string())
        throw Error(ErrorCode::SchemaMismatch,
                    "shared workflow metadata command returned no serialized metadata");
    return Json::parse(row.at("metadata").get<std::string>());
}
}

Session::Session(const OperationRegistry &operations, std::filesystem::path worker_executable,
                 std::filesystem::path worker_configuration,
                 DevelopmentInvoker development_invoker,
                 ServiceEnsurer service_ensurer)
    : operations_(operations), worker_executable_(std::move(worker_executable)),
      worker_configuration_(std::move(worker_configuration)),
      development_invoker_(std::move(development_invoker)),
      service_ensurer_(std::move(service_ensurer)) {}

Json Session::handle(const Json &request) {
    const auto id = request.value("id", Json(nullptr));
    const auto method = request.value("method", "");
    if (method == "initialized" && !request.contains("id")) return Json(nullptr);
    if (method == "initialize") return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"protocolVersion", "2025-03-26"}, {"capabilities", {{"tools", Json::object()}}}, {"serverInfo", {{"name", "streamfind-cpp"}, {"version", std::string(streamfind::version())}}}, {"instructions", detail::interface_guidance()}}}};
    if (method == "tools/list") {
            auto catalogue = detail::tools();
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"tools", catalogue}}}};
        }

    if (method != "tools/call") return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", -32601}, {"message", "Unsupported MCP method"}}}};
    const auto name = request.at("params").value("name", "");
    if (name.starts_with("dev_")) {
        if (!development_invoker_)
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"error", {{"code", -32601}, {"message", "Development tools are unavailable in this MCP runtime"}}}};
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(development_invoker_(name, arguments))}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::tool_error(error)}};
        }
    }
    if (name == "ensure_service") {
        try {
            if (!service_ensurer_)
                throw std::runtime_error("service lifecycle is unavailable in this MCP session");
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(service_ensurer_())}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "list_workflow_demos") {
        const auto result = api::run(api::ProjectCommand::list_workflow_demos,
                                     Json::object(), operations_);
        return {{"jsonrpc", "2.0"}, {"id", id},
                {"result", detail::operation_result(result)}};
    }
    if (name == "get_dependencies") {
        const auto result = api::run(api::ProjectCommand::get_dependencies,
                                     Json::object(), operations_);
        return {{"jsonrpc", "2.0"}, {"id", id},
                {"result", detail::operation_result(result)}};
    }
    if (name == "install_dependencies") {
        const auto arguments = request.at("params").value("arguments", Json::object());
        const auto result = api::run(api::ProjectCommand::install_dependencies,
                                     arguments, operations_);
        return {{"jsonrpc", "2.0"}, {"id", id},
                {"result", detail::operation_result(result)}};
    }
    if (name == "connect") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto project_path = arguments.at("project_path").get<std::string>();
            const auto attachment = service::attach_project(path_from_utf8(project_path));
            project_ = Json{{"project_path", project_path},
                            {"service_instance_id", attachment.service_instance_id},
                            {"session_id", attachment.session_id},
                            {"endpoint", attachment.endpoint}};
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"content", Json::array({{{"type", "text"}, {"text", Json{{{"status", "finished"}, {"info", "Project connected successfully."}}}.dump()}}})}}}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "get_plugins" || name == "get_modules" || name == "get_operations" || name == "get_operation" || name == "run_operation") {
        const auto arguments = request.at("params").value("arguments", Json::object());
        try {
            if (name == "run_operation") {
                const auto accepted = api::run(api::ProjectCommand::run_operation,
                                                arguments, operations_);
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(accepted)}};
            }
            const auto result = api::run(api::command_from_string(name),
                                         arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"content", Json::array({{{"type", "text"}, {"text", result.dump()}}})}}}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    const auto command = detail::command(name);

    if (name == "validate_workflow" || name == "set_workflow") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            if (!arguments.contains("project_path") ||
                (name == "set_workflow" && !arguments.contains("workflow")))
                throw Error(ErrorCode::InvalidArgument,
                            name == "set_workflow"
                                ? "Workflow update requires project_path and workflow"
                                : "Workflow validation requires project_path");
            const Json result = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"content", Json::array({{{"type", "text"}, {"text", result.dump()}}})}}}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "run_workflow") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            if (!arguments.contains("project_path"))
                throw Error(ErrorCode::InvalidArgument, "Workflow execution requires project_path");
            Json response = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::workflow_result(response)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "create" || name == "describe" || name == "validate" ||
        name == "get_project_plugins" ||
        name == "get_scheduler_settings" || name == "set_scheduler_settings" ||
        name == "get_scheduler_state" ||
        name == "get_workflow_metadata" ||
        name == "set_workflow_metadata" || name == "get_audit_trail") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto project_path = arguments.at("project_path").get<std::string>();
            if (name == "get_scheduler_settings" || name == "set_scheduler_settings" ||
                name == "get_scheduler_state") {
                const auto result = api::run(
                    api::command_from_string(name), arguments, operations_);
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(result)}};
            }
            if (name == "create") {
                const auto result = api::run(
                    api::command_from_string(name), arguments, operations_);
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(detail::first_table_row(result))}};
            }
            if (name == "describe" || name == "get_project_plugins" ||
                name == "validate" || name == "get_audit_trail") {
                const auto shared_result = api::run(
                    api::command_from_string(name), arguments, operations_);
                Json result = shared_result;
                if (name == "describe" && shared_result.is_object() &&
                    shared_result.contains("columns")) {
                    result = Json::object();
                    for (auto column = shared_result.at("columns").begin();
                         column != shared_result.at("columns").end(); ++column) {
                        if (column.value().is_array() && !column.value().empty())
                            result[column.key()] = column.value().front();
                    }
                }
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(result)}};
            }
            if (name == "get_workflow_metadata" || name == "set_workflow_metadata") {
                const auto shared_result = api::run(
                    api::command_from_string(name), arguments, operations_);
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(
                                       detail::workflow_metadata_value(shared_result))}};
            }
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "add_operation" || name == "update_operation" ||
        name == "remove_operation" || name == "connect_operations" ||
        name == "update_connection" || name == "remove_connection") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            auto saved = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(saved)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "copy") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto result = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(result)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "get_workflow_execution" || name == "transition_execution" ||
        name == "cancel_execution") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto snapshot = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(snapshot)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (name == "close") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto result = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(result)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::tool_error(error)}};
        }
    }
    if (catalogue::is_result_list_command(name)) {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::result_data_response(api::run(
                        api::command_from_string(name), arguments, operations_))}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::tool_error(error)}};
        }
    }
    if (name == "get_workflow" || name == "resolve_operation_inputs") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto result = api::run(
                api::command_from_string(name), arguments, operations_);
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(result)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::tool_error(error)}};
        }
    }
    if (!command) return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", -32602}, {"message", "Unknown MCP tool"}}}};
    return {{"jsonrpc", "2.0"}, {"id", id},
            {"error", {{"code", -32602}, {"message", "MCP tool is not available through the service runtime"}}}};
    }

    Json handle(const Json &request, const OperationRegistry &operations) {
        return Session(operations).handle(request);
    }
    }
