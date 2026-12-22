/**
 * @file api.cpp
 * @brief JSON command facade over the streamfind Project API.
 */

#include "streamfind/api.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/service_runtime_client.hpp"
#include "streamfind/project_layout.hpp"


#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace streamfind::api {
namespace detail {

ProjectOptions options_from_request(const Json &request) {
    if (!request.is_object() || !request.contains("project_path")) {
        throw Error(ErrorCode::InvalidArgument, "Request requires project_path");
    }
    ProjectOptions options;
    options.database_path = ProjectLayout::from_container(
        path_from_utf8(request.at("project_path").get<std::string>())).database();
    if (request.contains("workflow_metadata")) options.workflow_metadata = request.at("workflow_metadata");
    return options;
}

Json project_json_table(const Json &row) {
    Json columns = Json::object();
    for (auto it = row.begin(); it != row.end(); ++it) columns[it.key()] = Json::array({it.value()});
    return {{"row_count", 1}, {"columns", std::move(columns)}};
}

std::string workflow_operation_id(const Json &value) {
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (value.is_string()) {
        const auto text = value.get<std::string>();
        std::size_t consumed = 0;
        try {
            const auto number = std::stoll(text, &consumed);
            if (consumed == text.size()) return std::to_string(number);
        } catch (const std::exception &) {
        }
    }
    throw Error(ErrorCode::InvalidArgument, "Workflow operation id must be an integer");
}

std::string artifact_operation_id(const Json &value) {
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (value.is_string()) return value.get<std::string>();
    return {};
}

std::string resolve_operation_instance(const Json &workflow, const std::string &operation_id,
                                       const std::string &requested_instance) {
    if (!requested_instance.empty()) return requested_instance;
    if (!workflow.is_object() || !workflow.contains("operations") ||
        !workflow.at("operations").is_array()) return operation_id;
    std::vector<std::string> matches;
    for (const auto &node : workflow.at("operations")) {
        if (!node.is_object() || node.value("operation", std::string{}) != operation_id ||
            !node.contains("id")) continue;
        try { matches.push_back(workflow_operation_id(node.at("id"))); }
        catch (const Error &) {}
    }
    if (matches.size() == 1) return matches.front();
    if (matches.size() > 1)
        throw Error(ErrorCode::InvalidArgument,
                    "operation_instance is required because the workflow contains multiple nodes for " + operation_id);
    return operation_id;
}

std::int64_t next_workflow_operation_id(const Json &workflow) {
    std::int64_t maximum = 0;
    const auto operations = workflow.value("operations", Json::array());
    for (const auto &operation : operations) {
        const auto id = operation.value("id", Json(nullptr));
        try {
            const auto text = id.is_string() ? id.get<std::string>()
                                             : id.is_number_integer() ? id.dump() : std::string{};
            std::size_t consumed = 0;
            const auto parsed = std::stoll(text, &consumed);
            if (consumed == text.size())
                maximum = std::max(maximum, static_cast<std::int64_t>(parsed));
        } catch (const std::exception &) {}
    }
    maximum = std::max(maximum, static_cast<std::int64_t>(operations.size()));
    if (maximum == std::numeric_limits<std::int64_t>::max())
        throw Error(ErrorCode::InvalidArgument, "workflow has no available integer operation id");
    return maximum + 1;
}

Json metadata_table(const Json &metadata) {
    return {{"row_count", 1}, {"columns", {{"metadata", Json::array({metadata.dump()})}}}};
}

using CommandBinding = std::pair<std::string_view, ProjectCommand>;

std::string command_route_from_syntax(const std::string &syntax) {
    std::istringstream words(syntax);
    std::string word;
    if (!(words >> word) || word != "streamfind") return {};
    std::string route;
    while (words >> word) {
        if (word.starts_with("--") || word.starts_with('<') ||
            word.starts_with('[') || word.starts_with('('))
            break;
        if (!route.empty()) route.push_back(' ');
        route += word;
    }
    return route;
}

const auto &command_bindings() {
    using namespace std::literals;
    static constexpr std::array bindings{
        CommandBinding{"create"sv, ProjectCommand::create},
        CommandBinding{"describe"sv, ProjectCommand::describe},
        CommandBinding{"get_workflow"sv, ProjectCommand::get_workflow},
        CommandBinding{"get_workflow_execution"sv, ProjectCommand::get_workflow_execution},
        CommandBinding{"transition_execution"sv, ProjectCommand::transition_execution},
        CommandBinding{"cancel_execution"sv, ProjectCommand::cancel_execution},
        CommandBinding{"set_workflow"sv, ProjectCommand::set_workflow},
        CommandBinding{"validate_workflow"sv, ProjectCommand::validate_workflow},
        CommandBinding{"validate"sv, ProjectCommand::validate},
        CommandBinding{"get_project_plugins"sv, ProjectCommand::get_project_plugins},
        CommandBinding{"copy"sv, ProjectCommand::copy},
        CommandBinding{"run_workflow"sv, ProjectCommand::run_workflow},
        CommandBinding{"get_scheduler_state"sv, ProjectCommand::get_scheduler_state},
        CommandBinding{"get_scheduler_settings"sv, ProjectCommand::get_scheduler_settings},
        CommandBinding{"set_scheduler_settings"sv, ProjectCommand::set_scheduler_settings},
        CommandBinding{"get_workflow_metadata"sv, ProjectCommand::get_workflow_metadata},
        CommandBinding{"set_workflow_metadata"sv, ProjectCommand::set_workflow_metadata},
        CommandBinding{"get_audit_trail"sv, ProjectCommand::get_audit_trail},
        CommandBinding{"close"sv, ProjectCommand::close},
        CommandBinding{"add_operation"sv, ProjectCommand::add_operation},
        CommandBinding{"update_operation"sv, ProjectCommand::update_operation},
        CommandBinding{"remove_operation"sv, ProjectCommand::remove_operation},
        CommandBinding{"connect_operations"sv, ProjectCommand::connect_operations},
        CommandBinding{"update_connection"sv, ProjectCommand::update_connection},
        CommandBinding{"remove_connection"sv, ProjectCommand::remove_connection},
        CommandBinding{"get_result_inventory"sv, ProjectCommand::get_result_inventory},
        CommandBinding{"get_current_result_inventory"sv, ProjectCommand::get_current_result_inventory},
        CommandBinding{"request_result"sv, ProjectCommand::request_result},
        CommandBinding{"resolve_operation_inputs"sv, ProjectCommand::resolve_operation_inputs},
        CommandBinding{"run_operation"sv, ProjectCommand::run_operation},
        CommandBinding{"list_workflow_demos"sv, ProjectCommand::list_workflow_demos},
        CommandBinding{"get_dependencies"sv, ProjectCommand::get_dependencies},
        CommandBinding{"install_dependencies"sv, ProjectCommand::install_dependencies},
        CommandBinding{"get_plugins"sv, ProjectCommand::get_plugins},
        CommandBinding{"get_modules"sv, ProjectCommand::get_modules},
        CommandBinding{"get_operations"sv, ProjectCommand::get_operations},
        CommandBinding{"get_operation"sv, ProjectCommand::get_operation},
    };
    return bindings;
}

} // namespace detail

ProjectCommand command_from_string(std::string_view name) {
    for (const auto &[id, command] : detail::command_bindings())
        if (name == id) return command;
    throw Error(ErrorCode::InvalidArgument, "Unknown Project command: " + std::string(name));
}

ProjectCommand command_from_cli_route(std::string_view route) {
    const auto entries = catalogue::entries_json();
    if (!entries)
        throw Error(ErrorCode::SchemaMismatch,
                    "Semantic catalogue is unavailable for CLI command lookup");
    std::optional<std::string> command_id;
    for (const auto &entry : *entries) {
        if (entry.value("kind", std::string{}) != "command") continue;
        const auto syntax = entry.value("interface", Json::object())
                                .value("cli_syntax", std::string{});
        if (syntax.empty() || detail::command_route_from_syntax(syntax) != route) continue;
        const auto id = entry.value("canonical_id", std::string{});
        try {
            (void)command_from_string(id);
        } catch (const Error &) {
            continue; // Session-scoped and process-local commands have adapter owners.
        }
        if (command_id)
            throw Error(ErrorCode::SchemaMismatch,
                        "Semantic catalogue has duplicate CLI route: " + std::string(route));
        command_id = id;
    }
    if (!command_id)
        throw Error(ErrorCode::InvalidArgument,
                    "Unknown or unbound CLI command route: " + std::string(route));
    return command_from_string(*command_id);
}

std::vector<std::string> registered_command_ids() {
    std::vector<std::string> ids;
    ids.reserve(detail::command_bindings().size());
    for (const auto &[id, command] : detail::command_bindings()) {
        (void)command;
        ids.emplace_back(id);
    }
    return ids;
}

Json run(ProjectCommand command, const Json &request, const OperationRegistry &registry) {
    switch (command) {
    case ProjectCommand::list_workflow_demos:
        return service::list_workflow_demos();
    case ProjectCommand::get_dependencies:
        return service::get_dependencies();
    case ProjectCommand::install_dependencies:
        return service::install_dependencies(request);
    case ProjectCommand::get_plugins:
        return catalogue::query_operations("get_plugins", request);
    case ProjectCommand::get_modules:
        return catalogue::query_operations("get_modules", request);
    case ProjectCommand::get_operations:
        return catalogue::query_operations("get_operations", request);
    case ProjectCommand::get_operation:
        return catalogue::query_operations("get_operation", request);
    case ProjectCommand::get_scheduler_settings:
        return run_scheduler_command("get_scheduler_settings", request);
    case ProjectCommand::set_scheduler_settings:
        return run_scheduler_command("set_scheduler_settings", request);
    case ProjectCommand::create: {
        auto options = detail::options_from_request(request);
        const auto attachment = service::create_project(
            options.database_path.parent_path(), options.workflow_metadata);
        return detail::project_json_table(service::get_project(attachment));
    }
    case ProjectCommand::describe: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return detail::project_json_table(service::get_project(attachment));
    }
    case ProjectCommand::get_workflow: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::get_workflow(attachment);
    }
    case ProjectCommand::validate_workflow: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        const auto workflow = request.contains("workflow") ? request.at("workflow") : Json(nullptr);
        return service::validate_workflow(attachment, workflow);
    }
    case ProjectCommand::validate: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::validate_workflow(attachment);
    }
    case ProjectCommand::get_project_plugins: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::get_project(attachment).value("plugins", Json::array());
    }

    case ProjectCommand::copy: {
        if (!request.contains("destination_project_path")) {
            throw Error(ErrorCode::InvalidArgument, "Request requires destination_project_path");
        }
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::copy_project(attachment,
            path_from_utf8(request.at("destination_project_path").get<std::string>()));
    }
    case ProjectCommand::set_workflow: {
        if (!request.contains("workflow")) throw Error(ErrorCode::InvalidArgument, "Request requires workflow");
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::save_workflow(attachment, request.at("workflow"));
    }
    case ProjectCommand::get_workflow_execution: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        auto snapshot = request.contains("operation_instance")
            ? service::operation_snapshot(
                  attachment, detail::workflow_operation_id(request.at("operation_instance")))
            : service::workflow_snapshot(attachment);
        snapshot["execution_model"] = "service_runtime";
        return snapshot;
    }
    case ProjectCommand::create_workflow_execution: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::start_workflow(attachment, request.value("execution_mode", std::string{"detailed"}));
    }
    case ProjectCommand::get_execution: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::workflow_snapshot(attachment);
    }
    case ProjectCommand::list_executions: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::workflow_snapshot(attachment);
    }
    case ProjectCommand::transition_execution: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        const auto status = request.at("status").get<std::string>();
        if (status == "running")
            service::start_workflow(attachment, request.value("execution_mode", std::string{"detailed"}));
        else if (status == "cancelling" || status == "cancelled")
            service::cancel_workflow(attachment);
        else
            throw Error(ErrorCode::InvalidArgument,
                        "transition_execution supports running, cancelling, and cancelled through the service runtime");
        auto snapshot = service::workflow_snapshot(attachment);
        snapshot["execution_model"] = "service_runtime";
        return snapshot;
    }
    case ProjectCommand::cancel_execution: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        service::cancel_workflow(attachment);
        auto snapshot = service::workflow_snapshot(attachment);
        snapshot["execution_model"] = "service_runtime";
        return snapshot;
    }

    case ProjectCommand::add_operation: {
        if (!request.contains("operation"))
            throw Error(ErrorCode::InvalidArgument, "Request requires operation");
        if (request.contains("operation_id"))
            throw Error(ErrorCode::InvalidArgument, "operation_id is assigned automatically; omit it");
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        const auto workflow = service::get_workflow(attachment);
        auto updated = workflow;
        const auto assigned_id = detail::next_workflow_operation_id(updated);
        updated["operations"].push_back({{"id", assigned_id},
            {"operation", request.at("operation")},
            {"parameters", request.value("parameters", Json::object())},
            {"inputs", request.value("inputs", Json::object())},
            {"position", request.value("position", Json::object())}});
        auto saved = service::save_workflow(attachment, updated, false);
        saved["assigned_operation_id"] = assigned_id;
        return saved;
    }
    case ProjectCommand::update_operation: {
        if (!request.contains("operation_id"))
            throw Error(ErrorCode::InvalidArgument, "Request requires operation_id");
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        auto workflow = service::get_workflow(attachment);
        const auto id = detail::workflow_operation_id(request.at("operation_id"));
        auto &operations = workflow["operations"];
        const auto node = std::find_if(operations.begin(), operations.end(), [&](const Json &item) {
            return detail::workflow_operation_id(item.at("id")) == id;
        });
        if (node == operations.end())
            throw Error(ErrorCode::InvalidArgument, "Unknown workflow operation node ID: " + id);
        const auto patch = request.value("patch", Json::object());
        if (!patch.is_object())
            throw Error(ErrorCode::InvalidArgument, "patch must be an object");
        for (auto item = patch.begin(); item != patch.end(); ++item) {
            if (item.key() != "operation" && item.key() != "parameters" &&
                item.key() != "inputs" && item.key() != "position")
                throw Error(ErrorCode::InvalidArgument, "Unsupported workflow operation patch field: " + item.key());
            (*node)[item.key()] = item.value();
        }
        return service::save_workflow(attachment, workflow, false);
    }
    case ProjectCommand::remove_operation: {
        if (!request.contains("operation_id"))
            throw Error(ErrorCode::InvalidArgument, "Request requires operation_id");
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        auto workflow = service::get_workflow(attachment);
        const auto id = detail::workflow_operation_id(request.at("operation_id"));
        auto &operations = workflow["operations"];
        const auto before = operations.size();
        operations.erase(std::remove_if(operations.begin(), operations.end(), [&](const Json &item) {
            return detail::workflow_operation_id(item.at("id")) == id;
        }), operations.end());
        if (operations.size() == before)
            throw Error(ErrorCode::InvalidArgument, "Unknown workflow operation node ID: " + id);
        auto &connections = workflow["connections"];
        connections.erase(std::remove_if(connections.begin(), connections.end(), [&](const Json &item) {
            return detail::workflow_operation_id(item.at("source_operation")) == id ||
                   detail::workflow_operation_id(item.at("target_operation")) == id;
        }), connections.end());
        return service::save_workflow(attachment, workflow, false);
    }
    case ProjectCommand::connect_operations: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        auto workflow = service::get_workflow(attachment);
        workflow["connections"].push_back({
            {"source_operation", request.at("source_operation")},
            {"source_port", request.at("source_port")},
            {"target_operation", request.at("target_operation")},
            {"target_port", request.at("target_port")}});
        return service::save_workflow(attachment, workflow, false);
    }
    case ProjectCommand::update_connection:
    case ProjectCommand::remove_connection: {
        if (!request.contains("connection_index") || !request.at("connection_index").is_number_integer() ||
            request.at("connection_index").get<std::int64_t>() < 0)
            throw Error(ErrorCode::InvalidArgument, "Request requires a nonnegative connection_index");
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        auto workflow = service::get_workflow(attachment);
        const auto revision = request.find("definition_revision");
        if (revision == request.end() || !revision->is_number_integer() || revision->get<std::int64_t>() < 1)
            throw Error(ErrorCode::InvalidArgument, "Request requires a positive definition_revision");
        if (workflow.at("metadata").at("definition_revision") != *revision)
            throw Error(ErrorCode::WorkflowValidation, "Workflow definition changed. Read the current workflow before editing a connection.");
        auto &connections = workflow["connections"];
        const auto index = static_cast<std::size_t>(request.at("connection_index").get<std::int64_t>());
        if (index >= connections.size())
            throw Error(ErrorCode::InvalidArgument, "connection_index is outside the workflow connection list");
        if (command == ProjectCommand::remove_connection) {
            connections.erase(connections.begin() + static_cast<Json::difference_type>(index));
        } else {
            for (const auto *key : {"source_operation", "source_port", "target_operation", "target_port"})
                if (!request.contains(key))
                    throw Error(ErrorCode::InvalidArgument, std::string("Request requires ") + key);
            connections[index] = Json{{"source_operation", request.at("source_operation")},
                                      {"source_port", request.at("source_port")},
                                      {"target_operation", request.at("target_operation")},
                                      {"target_port", request.at("target_port")}};
        }
        return service::save_workflow(attachment, workflow, false);
    }
    case ProjectCommand::get_result_inventory: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        auto inventory = service::get_results(attachment);
        for (auto &artifact : inventory) artifact.erase("payload");
        return inventory;
    }
    case ProjectCommand::get_current_result_inventory: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        auto inventory = service::get_current_results(attachment);
        for (auto &artifact : inventory) artifact.erase("payload");
        return inventory;
    }
    case ProjectCommand::request_result: {
        for (const auto *field : {"result_id", "operation", "output_port"})
            if (request.contains(field) && !request.at(field).is_string())
                throw Error(ErrorCode::InvalidArgument,
                            std::string(field) + " must be a string");
        if (request.contains("operation_instance"))
            (void)detail::workflow_operation_id(request.at("operation_instance"));
        std::optional<std::int64_t> workflow_revision;
        if (request.contains("workflow_revision")) {
            const auto &value = request.at("workflow_revision");
            if (!value.is_number_integer() ||
                (value.is_number_unsigned() &&
                 value.get<std::uint64_t>() >
                     static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) ||
                (!value.is_number_unsigned() && value.get<std::int64_t>() < 0))
                throw Error(ErrorCode::InvalidArgument,
                            "workflow_revision must be a nonnegative integer");
            workflow_revision = value.get<std::int64_t>();
        }
        if (request.contains("include_data") && !request.at("include_data").is_boolean())
            throw Error(ErrorCode::InvalidArgument, "include_data must be a boolean");
        int result_limit = 1000;
        if (request.contains("limit")) {
            const auto &value = request.at("limit");
            if (!value.is_number_integer())
                throw Error(ErrorCode::InvalidArgument, "limit must be an integer");
            if (value.is_number_unsigned()) {
                result_limit = static_cast<int>(std::min<std::uint64_t>(
                    value.get<std::uint64_t>(), 10000));
            } else {
                result_limit = static_cast<int>(std::clamp<std::int64_t>(
                    value.get<std::int64_t>(), 1, 10000));
            }
            result_limit = std::max(result_limit, 1);
        }
        std::uint64_t result_offset = 0;
        if (request.contains("offset")) {
            const auto &value = request.at("offset");
            if (!value.is_number_integer())
                throw Error(ErrorCode::InvalidArgument, "offset must be an integer");
            if (value.is_number_unsigned()) {
                result_offset = value.get<std::uint64_t>();
            } else if (value.get<std::int64_t>() > 0) {
                result_offset = static_cast<std::uint64_t>(value.get<std::int64_t>());
            }
        }
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        const auto inventory = service::get_results(attachment);
        Json result = Json::array();
        for (const auto &artifact : inventory) {
            if (request.contains("result_id") && artifact.value("result_id", "") != request.at("result_id").get<std::string>()) continue;
            if (request.contains("operation") && artifact.value("producer_operation", "") != request.at("operation").get<std::string>()) continue;
            if (request.contains("operation_instance") &&
                detail::artifact_operation_id(artifact.value("producer_instance", Json(nullptr))) !=
                    detail::workflow_operation_id(request.at("operation_instance"))) continue;
            if (request.contains("output_port") &&
                artifact.value("output_port_id", artifact.value("contract_id", "")) !=
                    request.at("output_port").get<std::string>()) continue;
            if (workflow_revision && artifact.value("workflow_revision", Json(nullptr)) != *workflow_revision) continue;
            auto descriptor = artifact;
            descriptor.erase("payload");
            result.push_back(std::move(descriptor));
        }
        if (!request.value("include_data", false)) return result;
        if (result.size() != 1)
            throw Error(ErrorCode::InvalidArgument,
                        "include_data requires exactly one result selector; provide result_id, operation_instance, or output_port");
        auto artifact = result.front();
        if (artifact.value("representation", "") == "table") {
            if (!request.contains("columns") || !request.at("columns").is_array() ||
                request.at("columns").empty())
                throw Error(ErrorCode::InvalidArgument,
                            "table include_data requires an explicit non-empty columns array");
            for (const auto &column : request.at("columns"))
                if (!column.is_string() || column.get<std::string>().empty())
                    throw Error(ErrorCode::InvalidArgument,
                                "table columns must contain non-empty strings");
            Json query{{"result_id", artifact.value("result_id", "")},
                       {"mode", "page"},
                       {"columns", request.at("columns")},
                       {"limit", result_limit},
                       {"offset", result_offset}};
            if (request.contains("columns")) query["columns"] = request.at("columns");
            if (request.contains("filters")) query["filters"] = request.at("filters");
            const auto data = service::get_result_data(attachment, query);
            artifact["data"] = data.value("rows", Json::array());
            artifact["columns"] = data.value("columns", Json::array());
            artifact["row_count"] = data.value("total_rows", 0);
            artifact["limit"] = data.value("limit", result_limit);
            artifact["offset"] = data.value("offset", result_offset);
            artifact["returned_rows"] = data.value("returned_rows", artifact["data"].size());
            artifact["has_more"] = data.value("has_more", false);
        } else if (artifact.value("representation", "") == "json") {
            if (artifact.value("status", "") != "published")
                throw Error(ErrorCode::MethodExecution,
                            artifact.value("availability_error", "Result is unavailable"));
            const auto data = service::get_result_data(
                attachment, Json{{"result_id", artifact.value("result_id", std::string{})}});
            if (!data.is_object() || !data.contains("payload"))
                throw Error(ErrorCode::MethodExecution,
                            "The selected JSON result did not return a payload.");
            artifact["data"] = data.at("payload");
        } else {
            throw Error(ErrorCode::InvalidArgument,
                        "include_data is supported only for JSON and Arrow table results");
        }
        artifact.erase("payload");
        return Json::array({std::move(artifact)});
    }
    case ProjectCommand::resolve_operation_inputs: {
        if (!request.contains("operation_id"))
            throw Error(ErrorCode::InvalidArgument, "Request requires operation_id");
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::resolve_workflow_inputs(attachment, detail::workflow_operation_id(request.at("operation_id")));
    }
    case ProjectCommand::run_operation: {
        if (!request.contains("operation") || !request.at("operation").is_string())
            throw Error(ErrorCode::InvalidArgument, "Request requires an operation identifier");
        const auto operation_id = request.at("operation").get<std::string>();
        // The runtime service owns the enabled plugin registry. The CLI adapter
        // intentionally does not load plugin code, so validating against its
        // local OperationRegistry would reject valid package operations here.
        // start_operation performs the authoritative operation lookup.
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        const auto workflow = service::get_workflow(attachment);
        const auto requested_instance = request.contains("operation_instance")
            ? detail::workflow_operation_id(request.at("operation_instance")) : std::string{};
        const auto instance = detail::resolve_operation_instance(
            workflow, operation_id, requested_instance);
        auto parameters = request.value("arguments", Json::object());
        if (!parameters.is_object())
            throw Error(ErrorCode::InvalidArgument, "arguments must be a JSON object");
        const auto inputs = request.value("inputs", Json(nullptr));
        auto scope = request.value("scope", Json(nullptr));
        if (scope.is_object() && scope.empty()) scope = nullptr;
        if (scope.is_null() && parameters.empty() && workflow.is_object()) {
            for (const auto &node : workflow.value("operations", Json::array())) {
                if (node.is_object() && node.contains("id") &&
                    detail::artifact_operation_id(node.at("id")) == instance) {
                    parameters = node.value("parameters", Json::object());
                    break;
                }
            }
        }
        auto accepted = service::start_operation(attachment, operation_id,
                                                 parameters, instance, inputs, scope);
        accepted["message"] = "Operation accepted by the service. Poll get_workflow_execution with this operation_instance for status, then inspect get_result_inventory.";
        return accepted;
    }

    case ProjectCommand::run_workflow: {
        const auto project_path = detail::options_from_request(request).database_path.parent_path();
        const auto attachment = service::attach_project(project_path);
        const auto workflow = service::get_workflow(attachment);
        return {{"result", service::start_workflow(
                               attachment, request.value("execution_mode", std::string{"detailed"}))},
                {"workflow", workflow}};
    }
    case ProjectCommand::get_project_configuration: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::get_project_configuration(attachment);
    }
    case ProjectCommand::set_project_configuration: {
        if (!request.contains("configuration") || !request.contains("configuration_revision"))
            throw Error(ErrorCode::InvalidArgument, "Request requires configuration and configuration_revision");
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        return service::set_project_configuration(attachment, request.at("configuration"),
            request.at("configuration_revision").get<std::int64_t>());
    }
    case ProjectCommand::get_workflow_metadata: {
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        auto metadata = service::get_workflow(attachment).value("metadata", Json::object());
        for (const auto *key : {"schema_version", "workflow_id", "version", "definition_revision"})
            metadata.erase(key);
        return detail::metadata_table(metadata);
    }
    case ProjectCommand::set_workflow_metadata: {
        if (!request.contains("workflow_metadata") || !request.contains("definition_revision"))
            throw Error(ErrorCode::InvalidArgument, "Request requires workflow_metadata and definition_revision");
        const auto &revision_value = request.at("definition_revision");
        if (!revision_value.is_number_integer() ||
            (revision_value.is_number_unsigned() &&
             revision_value.get<std::uint64_t>() >
                 static_cast<std::uint64_t>(std::numeric_limits<int>::max())) ||
            (!revision_value.is_number_unsigned() &&
             (revision_value.get<std::int64_t>() < 1 ||
              revision_value.get<std::int64_t>() > std::numeric_limits<int>::max())))
            throw Error(ErrorCode::InvalidArgument,
                        "definition_revision must be a positive integer");
        const auto attachment = service::attach_project(detail::options_from_request(request).database_path.parent_path());
        auto workflow = service::get_workflow(attachment);
        if (workflow.value("metadata", Json::object()).value("definition_revision", 0) != revision_value.get<int>())
            throw Error(ErrorCode::InvalidArgument, "Workflow definition revision is stale; read the latest workflow and retry");
        Json metadata = Json::object();
        for (const auto *key : {"schema_version", "workflow_id", "version", "definition_revision"})
            metadata[key] = workflow.at("metadata").at(key);
        for (auto item = request.at("workflow_metadata").begin();
             item != request.at("workflow_metadata").end(); ++item)
            if (item.key() != "schema_version" && item.key() != "workflow_id" &&
                item.key() != "version" && item.key() != "definition_revision")
                metadata[item.key()] = item.value();
        workflow["metadata"] = std::move(metadata);
        const auto saved = service::save_workflow(attachment, workflow);
        auto saved_metadata = saved.value("workflow", Json::object()).value("metadata", Json::object());
        for (const auto *key : {"schema_version", "workflow_id", "version", "definition_revision"})
            saved_metadata.erase(key);
        return detail::metadata_table(saved_metadata);
    }
    case ProjectCommand::get_scheduler_state: {
        return run_scheduler_command("get_scheduler_state", request);
    }

    case ProjectCommand::get_audit_trail: {
        const auto attachment = service::attach_project(
            detail::options_from_request(request).database_path.parent_path());
        return service::get_audit_trail(attachment);
    }
    case ProjectCommand::close: {
            const auto attachment = service::attach_project(
                detail::options_from_request(request).database_path.parent_path());
            return service::close_project(attachment);
        }
        }
    throw Error(ErrorCode::InvalidArgument, "Unsupported Project command");
}

Json run_scheduler_command(std::string_view command, const Json &arguments) {
    if (!arguments.is_object() || !arguments.contains("project_path") ||
        !arguments.at("project_path").is_string())
        throw Error(ErrorCode::InvalidArgument, "Scheduler command requires project_path");

    if (command == "get_scheduler_settings") {
        const auto attachment = service::attach_project(
            path_from_utf8(arguments.at("project_path").get<std::string>()));
        const auto configuration = service::get_project_configuration(attachment);
        return {{"scheduler_settings", configuration.value("scheduler", Json::object())},
                {"configuration_revision", configuration.value("configuration_revision", std::int64_t{0})}};
    }

    if (command == "set_scheduler_settings") {
        if (!arguments.contains("scheduler_settings") ||
            !arguments.at("scheduler_settings").is_object() ||
            !arguments.contains("configuration_revision") ||
            !arguments.at("configuration_revision").is_number_integer())
            throw Error(ErrorCode::InvalidArgument,
                        "Scheduler settings update requires an object and integer configuration_revision");
        const auto &revision_value = arguments.at("configuration_revision");
        if ((revision_value.is_number_unsigned() &&
             revision_value.get<std::uint64_t>() >
                 static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) ||
            revision_value.get<std::int64_t>() < 1)
            throw Error(ErrorCode::InvalidArgument,
                        "configuration_revision must be a positive integer");
        const auto attachment = service::attach_project(
            path_from_utf8(arguments.at("project_path").get<std::string>()));
        const auto saved = service::set_project_configuration(
            attachment,
            Json{{"configuration_schema_version", 2},
                 {"scheduler", arguments.at("scheduler_settings")}},
            revision_value.get<std::int64_t>());
        return {{"scheduler_settings", saved.value("scheduler", Json::object())},
                {"configuration_revision", saved.value("configuration_revision", std::int64_t{0})}};
    }

    if (command == "get_scheduler_state") {
        const auto read_page_value = [&arguments](const char *field,
                                                   std::uint64_t default_value,
                                                   std::uint64_t maximum) {
            if (!arguments.contains(field)) return default_value;
            const auto &value = arguments.at(field);
            if (!value.is_number_integer() ||
                (value.is_number_unsigned() && value.get<std::uint64_t>() > maximum) ||
                (!value.is_number_unsigned() &&
                 (value.get<std::int64_t>() < 0 ||
                  static_cast<std::uint64_t>(value.get<std::int64_t>()) > maximum)))
                throw Error(ErrorCode::InvalidArgument,
                            std::string(field) + " must be a nonnegative integer in range");
            return value.get<std::uint64_t>();
        };
        const auto history_limit = read_page_value("history_limit", 100, 1000);
        const auto history_offset = read_page_value(
            "history_offset", 0, std::numeric_limits<std::size_t>::max());
        if (history_limit == 0)
            throw Error(ErrorCode::InvalidArgument, "history_limit must be between 1 and 1000");
        const auto attachment = service::attach_project(
            path_from_utf8(arguments.at("project_path").get<std::string>()));
        return service::get_scheduler_state(
            attachment, static_cast<std::size_t>(history_limit),
            static_cast<std::size_t>(history_offset));
    }

    throw Error(ErrorCode::InvalidArgument,
                "Unknown scheduler command: " + std::string(command));
}

} // namespace streamfind::api
