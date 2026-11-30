#include "streamfind/mcp.hpp"
#include "streamfind/api.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/version.hpp"
#include "streamfind/service_runtime_client.hpp"
#include "streamfind/project_layout.hpp"
#include <cstdlib>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <utility>
#include <vector>

namespace streamfind::mcp {

const OperationRegistry &operations() {
    static const OperationRegistry registry;
    return registry;
}

namespace detail {
Json tool(const char *name, const char *description, Json properties, Json required) {
    return {{"name", name}, {"description", description},
            {"inputSchema", {{"type", "object"}, {"properties", properties}, {"required", required}}}};
}

bool is_executable_operation(const Json &entry) {
    return entry.value("kind", "") == "operation" && entry.value("exposed", false) &&
           entry.value("executable", false);
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

std::string operation_instance_id(const Json &value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    throw Error(ErrorCode::InvalidArgument, "operation_id must be a string or integer");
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

std::string resolve_operation_instance(const Json &workflow, const std::string &operation_id,
                                       const std::string &requested_instance) {
    if (!requested_instance.empty()) return requested_instance;
    if (!workflow.is_object() || !workflow.contains("operations") ||
        !workflow.at("operations").is_array()) return operation_id;

    std::vector<std::string> matching_instances;
    for (const auto &node : workflow.at("operations")) {
        if (!node.is_object() || node.value("operation", std::string{}) != operation_id ||
            !node.contains("id")) continue;
        try {
            matching_instances.push_back(operation_instance_id(node.at("id")));
        } catch (const Error &) {
            continue;
        }
    }
    if (matching_instances.size() == 1) return matching_instances.front();
    if (matching_instances.size() > 1)
        throw Error(ErrorCode::InvalidArgument,
                    "operation_instance is required because the workflow contains multiple nodes for " + operation_id);
    return operation_id;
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

Json workflow_demos(const OperationRegistry &registry,
                    const std::vector<std::filesystem::path> &directories) {
    Json workflows = Json::array();
    Json diagnostics = Json::array();
    std::set<std::filesystem::path> files;
    for (const auto &directory : directories) {
        std::error_code error;
        if (!std::filesystem::exists(directory, error)) {
            diagnostics.push_back({{"path", directory.string()},
                                   {"message", error ? error.message()
                                                     : "workflow resources directory does not exist"}});
            continue;
        }
        if (!std::filesystem::is_directory(directory, error)) {
            diagnostics.push_back({{"path", directory.string()},
                                  {"message", error ? error.message() : "workflow resources path is not a directory"}});
            continue;
        }
        for (std::filesystem::directory_iterator iterator(directory, error), end;
             !error && iterator != end; iterator.increment(error)) {
            if (!iterator->is_regular_file(error) || iterator->path().extension() != ".json") continue;
            files.insert(iterator->path());
        }
        if (error) diagnostics.push_back({{"path", directory.string()}, {"message", error.message()}});
    }
    for (const auto &file : files) {
        try {
            std::ifstream input(file);
            if (!input) throw std::runtime_error("unable to open workflow demo file");
            const auto document = Json::parse(std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()));
            const auto workflow_json = document.contains("workflow") ? document.at("workflow") : document;
            auto workflow = Workflow::from_json(workflow_json);
            workflow.validate(registry);
            const auto metadata = document.value("metadata", Json::object());
            const auto id = metadata.value("id", file.stem().string());
            workflows.push_back({{"id", id}, {"name", metadata.value("name", workflow.name.empty() ? id : workflow.name)},
                                 {"description", metadata.value("description", "Workflow demonstration")},
                                 {"use_case", metadata.value("use_case", "")}, {"plugin", metadata.value("plugin", "")},
                                 {"workflow", workflow.to_json()}});
        } catch (const std::exception &error) {
            diagnostics.push_back({{"path", file.string()}, {"message", error.what()}});
        }
    }
    return Json{{"workflows", workflows}, {"diagnostics", diagnostics}};
}

Json tools() {
    // Keep the initial MCP surface stable and small. Plugin operations are
    // discovered through the query tools below and invoked through
    // run_operation rather than being registered as one tool per operation.
    const auto catalogue = streamfind::catalogue::tools_json();
    Json result = catalogue ? *catalogue : Json::array();
    Json supported_catalogue_commands = Json::array();
    for (const auto &entry : result) {
        const auto name = entry.value("name", std::string{});
        if (name != "create_workflow_execution" && name != "get_execution" &&
            name != "list_executions")
            supported_catalogue_commands.push_back(entry);
    }
    result = std::move(supported_catalogue_commands);
    result.push_back(tool("get_plugins", "List plugins that provide exposed operations.", Json::object(), Json::array()));
    result.push_back(tool("get_modules", "List operation modules available in a plugin.",
                          Json{{"plugin", {{"type", "string"}}}}, Json::array({"plugin"})));
    result.push_back(tool("get_operations", "List exposed executable operations for a plugin and optional module, with optional search.",
                          Json{{"plugin", {{"type", "string"}}}, {"module", {{"type", "string"}}},
                               {"search", {{"type", "string"}}}},
                          Json::array({"plugin"})));
    result.push_back(tool("get_operation", "Return the full catalogue definition for one operation.",
                          Json{{"operation", {{"type", "string"}}}}, Json::array({"operation"})));
    result.push_back(tool("list_workflow_demos", "List validated workflow demos from enabled package plugins. Demo resources are resolved relative to the MCP executable configuration; malformed or unreadable demo files are returned in diagnostics.", Json::object(), Json::array()));
    result.push_back(tool("run_operation", "Run one canonical plugin operation against a project database. If exactly one matching workflow node exists, its parameters, inputs, and result-port identity are used automatically. Supply operation_instance when multiple matching nodes exist. Entry operations may run directly; operations with typed inputs require an existing graph binding or explicit inputs.",
                          Json{{"operation", {{"type", "string"}}},
                               {"project_path", {{"type", "string"}}},
                               {"arguments", {{"type", "object"}}},
                               {"operation_instance", {{"type", "integer"}, {"description", "Integer ID of an existing workflow node."}}},
                               {"inputs", {{"type", "object"}}}},
                          Json::array({"operation", "project_path"})));
    result.push_back(tool("get_dependencies", "List plugin-provided external dependencies and their current availability.",
                          Json{{"operation", {{"type", "string"}}}}, Json::array()));
    result.push_back(tool("install_dependencies", "Explicitly install selected plugin dependencies after reviewing their network and license requirements.",
                          Json{{"dependency_ids", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                               {"allow_network", {{"type", "boolean"}}}},
                          Json::array({"dependency_ids"})));

    result.push_back(tool("dev_doctor", "Inspect the packaged developer environment, registry compatibility, and retained source paths.",
                          Json{{"managed_home", {{"type", "string"}}}, {"workspace", {{"type", "string"}}},
                               {"sdk", {{"type", "string"}}}, {"package", {{"type", "string"}}}}, Json::array()));
    Json dev_list_properties = Json::object();
    dev_list_properties["target"] = Json{{"type", "string"}, {"enum", Json::array({"native", "viewer", "all"})}};
    dev_list_properties["managed_home"] = Json{{"type", "string"}};
    result.push_back(tool("dev_list", "List installed native plugins and viewers through streamfind-dev.",
                          dev_list_properties, Json::array()));
    Json dev_inspect_properties = Json::object();
    dev_inspect_properties["package"] = Json{{"type", "string"}};
    dev_inspect_properties["target"] = Json{{"type", "string"}, {"enum", Json::array({"native", "viewer"})}};
    dev_inspect_properties["managed_home"] = Json{{"type", "string"}};
    result.push_back(tool("dev_inspect", "Inspect a packaged native plugin or viewer without loading its code.",
                          dev_inspect_properties, Json::array({"package"})));
    result.push_back(tool("dev_task_status", "Read the status and bounded output of an asynchronous developer command.",
                          Json{{"task_id", {{"type", "string"}}}}, Json::array({"task_id"})));
    result.push_back(tool("dev_task_cancel", "Request cancellation of an asynchronous developer command.",
                          Json{{"task_id", {{"type", "string"}}}}, Json::array({"task_id"})));
    result.push_back(tool("dev_plugin_create", "Create a custom native plugin project through streamfind-dev.",
                          Json{{"name", {{"type", "string"}}}, {"workspace", {{"type", "string"}}}},
                          Json::array({"name"})));
    result.push_back(tool("dev_plugin_add_operation", "Add an operation to a custom native plugin project through streamfind-dev.",
                          Json{{"name", {{"type", "string"}}}, {"plugin", {{"type", "string"}}}},
                          Json::array({"name", "plugin"})));
    const auto dev_plugin_path = Json{{"plugin", {{"type", "string"}}},
                                      {"sdk", {{"type", "string"}}},
                                      {"build", {{"type", "string"}}},
                                      {"async", {{"type", "boolean"}}}};
    for (const auto *name : {"dev_plugin_build", "dev_plugin_test", "dev_plugin_validate", "dev_plugin_package"})
        result.push_back(tool(name, "Run the corresponding native plugin development command through streamfind-dev.",
                              dev_plugin_path, Json::array({"plugin", "sdk"})));
    result.push_back(tool("dev_plugin_rebuild", "Rebuild a native plugin from retained source against the selected SDK.",
                          dev_plugin_path, Json::array({"plugin", "sdk"})));
    result.push_back(tool("dev_plugin_install", "Install a validated native plugin package through streamfind-dev.",
                          Json{{"package", {{"type", "string"}}}, {"managed_home", {{"type", "string"}}}},
                          Json::array({"package"})));
    result.push_back(tool("dev_plugin_activate", "Activate an installed native plugin version through streamfind-dev.",
                          Json{{"id", {{"type", "string"}}}, {"version", {{"type", "string"}}}},
                          Json::array({"id"})));
    result.push_back(tool("dev_viewer_install", "Install a validated viewer package through streamfind-dev.",
                          Json{{"package", {{"type", "string"}}}, {"managed_home", {{"type", "string"}}}},
                          Json::array({"package"})));
    result.push_back(tool("dev_viewer_activate", "Activate an installed viewer version through streamfind-dev.",
                          Json{{"id", {{"type", "string"}}}, {"version", {{"type", "string"}}}},
                          Json::array({"id"})));
    result.push_back(tool("dev_viewer_create", "Create an independently buildable viewer project through streamfind-dev.",
                          Json{{"name", {{"type", "string"}}}, {"contract", {{"type", "string"}}}, {"workspace", {{"type", "string"}}}},
                          Json::array({"name", "contract"})));
    const auto dev_viewer_path = Json{{"viewer", {{"type", "string"}}},
                                      {"async", {{"type", "boolean"}}}};
    for (const auto *name : {"dev_viewer_build", "dev_viewer_test", "dev_viewer_validate", "dev_viewer_package"})
        result.push_back(tool(name, "Run the corresponding viewer development command through streamfind-dev.",
                              dev_viewer_path, Json::array({"viewer"})));

    // Core project commands are catalogue entries, but their shared project
    // scope is enforced by the MCP dispatcher rather than by an ontology
    // operation schema. Keep tools/list truthful for clients that construct
    // calls from the advertised JSON Schema.
    const auto schema = [](Json properties, Json required) {
        return Json{{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}};
    };
    const Json project_path = {{"type", "string"}, {"description", "Path to the .sf project folder."}};
    const Json operation_instance_reference = {
        {"type", "integer"},
        {"description", "Integer identifier of a workflow operation node."}};
    const Json project_path_schema = schema(Json{{"project_path", project_path}}, Json::array({"project_path"}));
    const Json workflow_execution_schema = schema(
        Json{{"project_path", project_path},
             {"operation_instance", {{"type", "integer"},
                                     {"description", "When supplied, return the durable status for this integer workflow node ID; otherwise return workflow status."}}}},
        Json::array({"project_path"}));
    const Json execution_mode = {{"type", "string"}, {"enum", {"detailed", "pipeline"}},
                                {"default", "detailed"},
                                {"description", "Result publication mode. detailed publishes each node result immediately; pipeline retains node results during execution and publishes them together when the run ends. Both modes retain results for inspection."}};
    const Json run_workflow_schema = schema(
        Json{{"project_path", project_path}, {"execution_mode", execution_mode}},
        Json::array({"project_path"}));
    const Json transition_execution_schema = schema(
        Json{{"project_path", project_path},
             {"status", {{"type", "string"}, {"enum", {"running", "cancelling", "cancelled"}}}},
             {"execution_mode", execution_mode}},
        Json::array({"project_path", "status"}));
    const Json workflow_metadata_schema = Json{{"type", "object"}, {"additionalProperties", true},
        {"required", Json::array({"name", "description"})},
        {"properties", Json{{"name", Json{{"type", "string"}, {"minLength", 1}}},
                             {"description", Json{{"type", "string"}, {"minLength", 1}}}}},
        {"description", "Metadata belonging to the saved workflow definition, including its name and description. Replacing this object changes workflow.metadata only, not operations or connections."}};
    const Json retry_policy_schema = Json{{"type", "object"}, {"additionalProperties", false},
        {"description", "Optional policy for failed scheduled workflow runs. max_retries counts additional attempts after the first failure; zero disables retries. Retries wait retry_delay_seconds between attempts. Cancelled or interrupted runs are not retried and suspend scheduling."},
        {"required", Json::array({"max_retries", "retry_delay_seconds"})},
        {"properties", Json{
            {"max_retries", Json{{"type", "integer"}, {"minimum", 0},
                {"description", "Number of additional attempts after the initial scheduled run fails. Use 0 to disable retries."}}},
            {"retry_delay_seconds", Json{{"type", "integer"}, {"minimum", 1},
                {"description", "Positive delay in seconds before each retry attempt."}}}}}};
    const Json trigger_schema = Json{{"oneOf", Json::array({
        Json{{"type", "object"}, {"additionalProperties", false},
             {"description", "Run on a fixed interval. The first automatic run is due after this period. Missed interval deadlines coalesce while another run is active."},
             {"required", Json::array({"type", "seconds"})},
             {"properties", Json{{"type", Json{{"const", "interval"}, {"description", "Select fixed-interval scheduling."}}},
                                  {"seconds", Json{{"type", "integer"}, {"minimum", 1},
                                      {"description", "Interval period in seconds; must be a positive integer."}}}}}},
        Json{{"type", "object"}, {"additionalProperties", false},
             {"description", "Run immediately when scheduling is activated and again after each successful run plus this delay. If failures exhaust retry_policy, this trigger is suspended until settings are changed."},
             {"required", Json::array({"type", "delay_seconds"})},
             {"properties", Json{{"type", Json{{"const", "after_completion"}, {"description", "Select scheduling after successful workflow completion."}}},
                                  {"delay_seconds", Json{{"type", "integer"}, {"minimum", 0},
                                      {"description", "Delay in seconds after a successful scheduled run before the next run; zero means immediately."}}}}}}})},
        {"description", "Choose exactly one trigger object: interval with seconds, or after_completion with delay_seconds."}};
    const Json scheduler_settings_schema = Json{{"type", "object"}, {"additionalProperties", false},
        {"description", "The complete scheduler settings object. This is the same object shown in the project settings UI and accepted by the CLI scheduler set command. Replace it as a whole; do not include configuration_schema_version, configuration_revision, schedules, workflow_id, or schedule IDs."},
        {"required", Json::array({"enabled", "execution_mode", "trigger"})},
        {"properties", Json{
            {"enabled", Json{{"type", "boolean"}, {"default", false},
                {"description", "Required boolean. Enables or disables automatic scheduling for this project's single saved workflow. Newly created projects default to false. A manual run remains available when disabled."}}},
            {"execution_mode", Json{{"type", "string"}, {"enum", {"detailed", "pipeline"}}, {"default", "detailed"},
                {"description", "Execution mode used by scheduled runs. detailed publishes node results during execution; pipeline publishes results when the workflow run ends."}}},
            {"trigger", trigger_schema},
            {"retry_policy", retry_policy_schema}}},
        {"examples", Json::array({Json{{"enabled", true}, {"execution_mode", "detailed"},
            {"trigger", Json{{"type", "interval"}, {"seconds", 300}}},
            {"retry_policy", Json{{"max_retries", 3}, {"retry_delay_seconds", 30}}}}})}};
    const Json create_schema = schema(Json{{"project_path", project_path},
                                           {"workflow_metadata", workflow_metadata_schema}},
                                      Json::array({"project_path"}));
    const Json workflow_schema = schema(Json{{"project_path", project_path}, {"workflow", {{"type", "object"}}}},
                                        Json::array({"project_path"}));
    const Json set_workflow_schema = schema(Json{{"project_path", project_path},
        {"workflow", Json{{"type", "object"},
            {"required", Json::array({"schema_version", "definition_revision", "operations", "connections"})},
            {"properties", Json{{"definition_revision", Json{{"type", "integer"},
                {"minimum", 1}, {"description", "Concurrency revision returned by get_workflow. Saving fails if another client has changed the workflow since this revision."}}}}},
            {"additionalProperties", true}}}},
                                            Json::array({"project_path", "workflow"}));
    const Json add_operation_schema = schema(
        Json{{"project_path", project_path},
             {"operation", {{"type", "string"}}}, {"parameters", {{"type", "object"}}},
             {"inputs", {{"type", "object"}}}, {"position", {{"type", "object"}}}},
        Json::array({"project_path", "operation"}));
    const Json connect_operations_schema = schema(
        Json{{"project_path", project_path}, {"source_operation", operation_instance_reference},
             {"source_port", {{"type", "string"}}}, {"target_operation", operation_instance_reference},
             {"target_port", {{"type", "string"}}}},
        Json::array({"project_path", "source_operation", "source_port", "target_operation", "target_port"}));
    const Json result_filter_schema = {
        {"type", "object"},
        {"properties", Json{
            {"column", {{"type", "string"}}},
            {"operator", {{"type", "string"},
                          {"enum", {"eq", "neq", "gt", "gte", "lt", "lte", "between", "in", "is_null", "is_not_null"}}}},
            {"value", Json::object()}, {"min", Json::object()}, {"max", Json::object()},
            {"values", {{"type", "array"}}}}},
        {"required", Json::array({"column"})}};
    const Json request_result_schema = schema(
        Json{{"project_path", project_path}, {"result_id", {{"type", "string"}, {"description", "Exact published result identifier."}}},
             {"operation", {{"type", "string"}, {"description", "Canonical producer operation identifier."}}},
             {"operation_instance", {{"type", "integer"}, {"description", "Integer workflow node ID that produced the result."}}},
             {"output_port", {{"type", "string"}, {"description", "Output contract or semantic port identifier."}}},
             {"workflow_revision", {{"type", "integer"}}},
             {"include_data", {{"type", "boolean"}, {"description", "Return the JSON payload or bounded table rows for exactly one selected result."}}},
             {"columns", {{"type", "array"}, {"items", {{"type", "string"}}},
                          {"minItems", 1}, {"description", "Arrow table result columns to return. Required when include_data is true for a table result."}}},
             {"filters", {{"type", "array"}, {"items", result_filter_schema}}},
             {"limit", Json{{"type", "integer"}, {"minimum", 1}, {"maximum", 10000}}},
             {"offset", Json{{"type", "integer"}, {"minimum", 0}}}},
        Json::array({"project_path"}));
    for (auto &entry : result) {
        const auto name = entry.value("name", "");
        if (name == "create") entry["inputSchema"] = create_schema;
        else if (name == "describe" || name == "connect" || name == "validate" ||
            name == "get_project_plugins" ||
            name == "get_workflow_metadata" ||
            name == "get_workflow" || name == "create_workflow_execution" ||
            name == "get_execution" || name == "list_executions" ||
            name == "cancel_execution" ||
            name == "get_audit_trail" || name == "get_result_inventory" ||
            name == "get_current_result_inventory" || name == "close")
            entry["inputSchema"] = project_path_schema;
        else if (name == "get_scheduler_settings") entry["inputSchema"] = schema(
            Json{{"project_path", Json{{"type", "string"},
                {"description", "Path to the .sf project whose scheduler settings should be read. The project must be open or accessible to the running service."}}}},
            Json::array({"project_path"}));
        else if (name == "get_scheduler_state") entry["inputSchema"] = schema(
            Json{{"project_path", project_path},
                 {"history_limit", Json{{"type", "integer"}, {"minimum", 1}, {"maximum", 1000},
                     {"default", 100}, {"description", "Maximum number of newest run-history entries to return."}}},
                 {"history_offset", Json{{"type", "integer"}, {"minimum", 0}, {"default", 0},
                     {"description", "Zero-based offset into run history ordered newest first. Increase by history_limit to fetch older pages."}}}},
            Json::array({"project_path"}));
        else if (name == "set_scheduler_settings") entry["inputSchema"] = schema(
            Json{{"project_path", project_path}, {"scheduler_settings", scheduler_settings_schema},
                 {"configuration_revision", Json{{"type", "integer"}, {"minimum", 1},
                    {"description", "Current configuration_revision returned by get_scheduler_settings. Stale revisions are rejected."}}}},
            Json::array({"project_path", "scheduler_settings", "configuration_revision"}));
        else if (name == "set_workflow_metadata") entry["inputSchema"] = schema(
            Json{{"project_path", project_path}, {"workflow_metadata", workflow_metadata_schema},
                 {"definition_revision", Json{{"type", "integer"}, {"minimum", 1},
                    {"description", "Current definition_revision returned by get_workflow; stale revisions are rejected."}}}},
            Json::array({"project_path", "workflow_metadata", "definition_revision"}));
        else if (name == "resolve_operation_inputs") entry["inputSchema"] = schema(
            Json{{"project_path", project_path},
                 {"operation_id", operation_instance_reference}},
            Json::array({"project_path", "operation_id"}));
        else if (name == "copy") entry["inputSchema"] = schema(
            Json{{"project_path", project_path},
                 {"destination_project_path", {{"type", "string"}}}},
            Json::array({"project_path", "destination_project_path"}));
        else if (name == "set_workflow") entry["inputSchema"] = set_workflow_schema;
        else if (name == "validate_workflow") entry["inputSchema"] = workflow_schema;
        else if (name == "add_operation") entry["inputSchema"] = add_operation_schema;
        else if (name == "connect_operations") entry["inputSchema"] = connect_operations_schema;
        else if (name == "request_result") entry["inputSchema"] = request_result_schema;
        else if (name == "run_workflow") entry["inputSchema"] = run_workflow_schema;
        else if (name == "transition_execution") entry["inputSchema"] = transition_execution_schema;
        else if (name == "get_workflow_execution") entry["inputSchema"] = workflow_execution_schema;

        if (name == "create") {
            entry["description"] = "Create a new .sf project workspace and its initial empty workflow. Optionally supply workflow_metadata for the workflow's name and description. Project configuration is initialized with scheduler settings disabled.";
            entry["_meta"]["streamfind"]["guidance"] = "Call create once with project_path. Use workflow_metadata for the saved workflow's name and description. Use get_project_configuration or get_scheduler_settings to inspect project settings; scheduler settings are initialized Off.";
        } else if (name == "add_operation") {
            entry["description"] = "Add one configured operation node to the persisted workflow graph. The service assigns the next integer node ID automatically.";
            entry["_meta"]["streamfind"]["guidance"] = "The node ID is assigned as one greater than the highest integer ID already in the workflow. Add every node with its final parameters before connecting typed ports. Use get_operation to inspect the operation schema.";
        } else if (name == "connect_operations") {
            entry["description"] = "Connect one operation output port to another operation input port in the persisted workflow graph.";
            entry["_meta"]["streamfind"]["guidance"] = "Use exact operation instance ids and semantic port ids. Connect all required inputs before validation.";
        } else if (name == "set_workflow") {
            entry["description"] = "Replace the complete saved workflow definition, including workflow metadata, operations, and typed connections.";
            entry["_meta"]["streamfind"]["guidance"] = "Read the latest workflow with get_workflow and preserve its definition_revision in the submitted workflow. A stale revision is rejected; reload and reconcile before retrying. For a metadata-only edit, use set_workflow_metadata so the operation graph is not resubmitted.";
        } else if (name == "get_scheduler_settings") {
            entry["description"] = "Read the complete scheduler settings for a project's single saved workflow. Returns scheduler_settings (enabled, execution_mode, one trigger, and optional retry_policy) plus configuration_revision. Use this tool before setting or changing automatic scheduling; the project starts with scheduling disabled. This does not read or modify workflow nodes.";
            entry["_meta"]["streamfind"]["guidance"] = "Use the returned scheduler_settings object as the canonical payload for both the app and CLI. Pass its configuration_revision unchanged to set_scheduler_settings. interval runs first after the configured period; after_completion runs immediately when activated, then after each successful run plus delay_seconds. The scheduler never overlaps runs; missed interval deadlines coalesce to one pending run. Workflow watcher, condition, and loop behavior belongs in workflow nodes.";
        } else if (name == "get_scheduler_state") {
            entry["description"] = "Read the project's scheduler runtime status, recent trigger occurrences, and a page of run history. Use get_scheduler_settings to read configuration or set_scheduler_settings to change it.";
            entry["_meta"]["streamfind"]["guidance"] = "Returns scheduler (null when no runtime record exists, otherwise one project's status), occurrences, run_history, history_limit, and history_offset. Run history is ordered newest first; increase history_offset by history_limit to fetch older pages. history_limit defaults to 100 and must be 1..1000. Inspect lifecycle, next_due, active launch, retries, diagnostics, and terminal outcomes here. This tool is read-only.";
        } else if (name == "set_scheduler_settings") {
            entry["description"] = "Replace the project's complete scheduler settings object in project.duckdb. Supply scheduler_settings and the current configuration_revision returned by get_scheduler_settings. The setter validates the full object and rejects stale revisions.";
            entry["_meta"]["streamfind"]["guidance"] = "First call get_scheduler_settings. Preserve the complete scheduler_settings object and edit only the desired fields, then pass the returned configuration_revision unchanged. Required fields: enabled (boolean), execution_mode (detailed|pipeline), and trigger (exactly {type: interval, seconds: positive integer} or {type: after_completion, delay_seconds: nonnegative integer}). Optional retry_policy is {max_retries: nonnegative integer, retry_delay_seconds: positive integer}; max_retries counts attempts after the initial failed scheduled run, and zero disables retries. Retry policy applies to scheduled failures with either trigger. Cancelled or interrupted runs are not retried and suspend scheduling; resaving settings reactivates it. Settings may be saved during a scheduled occurrence: that occurrence and its bounded retries keep the definition they started with, and the replacement takes effect after its final outcome. Disabling stops future automatic admissions while the active run finishes. Do not include configuration_schema_version, configuration_revision, schedules, workflow_id, or schedule IDs inside scheduler_settings. IDs are managed internally. Saving replaces the whole scheduler settings object. Scheduling is disabled by default; enabled=false does not change the workflow. A project never runs two workflow executions concurrently. Use workflow tools to edit nodes; use this tool only for run timing and execution mode.";
        } else if (name == "get_workflow_metadata") {
            entry["description"] = "Read metadata attached to the saved workflow definition, including its name and description.";
        } else if (name == "set_workflow_metadata") {
            entry["description"] = "Replace only metadata on the saved workflow definition, such as its name and description. Operations and connections are preserved.";
            entry["_meta"]["streamfind"]["guidance"] = "Call get_workflow immediately before this tool and pass its definition_revision. Supply the complete workflow_metadata object, including name and description. The update is revision-checked and preserves operations, connections, layout, and workflow result provenance.";
        } else if (name == "get_workflow") {
            entry["description"] = "Read the complete saved workflow definition, including metadata, operations, connections, and definition_revision.";
        } else if (name == "validate_workflow") {
            entry["description"] = "Validate the persisted operation graph and its parameters without executing it.";
            entry["_meta"]["streamfind"]["guidance"] = "Call after adding and connecting nodes; fix every validation error before run_workflow.";
        } else if (name == "run_workflow") {
            entry["description"] = "Execute the persisted connected operation graph. Both execution modes retain every completed node result for inspection after the run.";
            entry["_meta"]["streamfind"]["guidance"] = "Call only after validate_workflow succeeds. Use execution_mode=detailed to publish results as each node completes, or execution_mode=pipeline to publish retained results together when the run ends. Omit execution_mode to use detailed. Then inspect get_result_inventory and request_result.";
        } else if (name == "run_operation") {
            entry["description"] = "Submit one operation to the service runtime and return immediately with a run ID. The service owns execution and result publication after the MCP call returns.";
            entry["_meta"]["streamfind"]["guidance"] = "Use the returned operation_instance with get_workflow_execution to poll queued, running, cancelling, completed, failed, or cancelled state. Then inspect get_result_inventory for published outputs.";
        } else if (name == "get_workflow_execution") {
            entry["description"] = "Get service runtime status. Supply operation_instance to inspect a direct operation run; omit it to inspect the workflow run.";
            entry["_meta"]["streamfind"]["guidance"] = "The service retains the latest operation status for the project session and returns worker metadata when available. Poll until a terminal state, then inspect results.";
        } else if (name == "request_result") {
            entry["description"] = "Select one published operation output, optionally returning its JSON payload or bounded table rows.";
            entry["_meta"]["streamfind"]["guidance"] = "First call without include_data to discover candidates and inspect the schema. Then select one result. For table results, specify the columns you need; optional filters use the shared service query operators and are independent of the table's plugin.";
        }
    }
    return result;
}

const char *command(const std::string &name) {
    static const std::array commands = {
        "create", "describe", "validate", "get_project_plugins",
        "get_workflow_metadata", "set_workflow_metadata",
        "get_scheduler_settings", "set_scheduler_settings", "get_scheduler_state",
        "get_workflow", "get_workflow_execution", "transition_execution", "cancel_execution", "set_workflow", "validate_workflow",
        "run_workflow",
        "get_audit_trail", "copy", "close",
        "add_operation", "connect_operations", "get_result_inventory", "get_current_result_inventory",
        "request_result", "resolve_operation_inputs",

    };
    return std::find(commands.begin(), commands.end(), name) == commands.end() ? nullptr : name.c_str();
}

std::string interface_guidance() {
    return
        "StreamFind is a workflow-centric data-processing framework. A project is a "
        "DuckDB-backed workspace with derived plugins, ontology-defined operations, immutable "
        "results, workflow revisions, and execution history. Build processing workflows "
        "as an acyclic graph of operation instances: each operation has a unique instance "
        "id, parameters, typed input/output ports, and an operationSuccessSignal. Connect "
        "output ports to input ports or compatible parameters explicitly with "
        "source_operation, source_port, target_operation, and target_port. Use the "
        "target_port form parameter:<parameter_name> when a preceding result should "
        "supply a dynamic parameter value; this is useful for selectors, branching, "
        "loops, thresholds, and other generic control/dataflow operations. The runtime "
        "merges that result payload into the target operation parameters and validates "
        "the resulting parameter object. Do not infer dependencies from operation order "
        "or create next-operation edges.\n\n"
        "Workflow metadata is descriptive and is edited independently with get_workflow_metadata/set_workflow_metadata; the setter preserves operations and connections and requires the current definition_revision. Project identity and capabilities are derived by describe; project-specific runtime settings belong in project configuration. Scheduler settings are edited with get_scheduler_settings/set_scheduler_settings, persisted in project.duckdb, and protected by configuration_revision. Scheduling is opt-in and disabled by default. The canonical scheduler_settings object is shared by the app, CLI, and MCP; it contains enabled, execution_mode, trigger, and optional retry_policy, with no schedules array or caller-supplied IDs. The scheduler decides when a workflow run starts; conditional and loop behavior belongs to workflow nodes. Use set_workflow only when changing the complete workflow definition. "
        "Recommended agent workflow: call tools/list to discover callable MCP tools and "
        "schemas; create or describe a project; discover canonical operations with get_operations "
        "and inspect their full schemas with get_operation; use add_operation and "
        "connect_operations (or set_workflow for an atomic graph replacement); call "
        "validate_workflow; call get_workflow to confirm the saved graph; call run_workflow; "
        "then inspect the returned operation results, get_result_inventory, "
                "request_result, and resolve_operation_inputs. "
                "Visualization results are persisted results: use their result metadata and "
                "bounded text fallback in MCP, then open the saved workflow in the streamfind web app "
                "for rich interactive visualization. Table outputs are immutable published results "
        "by workflow revision, producer operation instance, and output contract. Use the result "
        "inventory rather than execution text as proof that an output is available to downstream "
        "operations. This operation-graph workflow is stateless at the MCP boundary: every "
        "project tool call carries project_path, and no connect or method session is needed.";
}

std::string tool_description(const Json &entry, const std::string &fallback) {
    std::string description = entry.value("label", fallback) + ": " + entry.value("definition", fallback);
    const auto guidance = entry.at("interface").value("guidance", "");
    if (!guidance.empty()) description += " Guidance: " + guidance;
    const auto model = entry.at("interface").value("invocation_model", "");
    if (!model.empty()) description += " Invocation model: " + model + ".";
    return description;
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
}

Session::Session(const OperationRegistry &operations, DependencyList dependencies,
                 DependencyInstaller installer, std::filesystem::path worker_executable,
                 std::filesystem::path worker_configuration,
                 WorkflowDemoDirectories workflow_demo_directories,
                 DevelopmentInvoker development_invoker)
    : operations_(operations), dependencies_(std::move(dependencies)), installer_(std::move(installer)),
      worker_executable_(std::move(worker_executable)), worker_configuration_(std::move(worker_configuration)),
      workflow_demo_directories_(std::move(workflow_demo_directories)),
      development_invoker_(std::move(development_invoker)) {}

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
                    {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "list_workflow_demos") {
        const auto directories = workflow_demo_directories_ ? workflow_demo_directories_()
                                                             : std::vector<std::filesystem::path>{};
        return {{"jsonrpc", "2.0"}, {"id", id},
                {"result", detail::operation_result(detail::workflow_demos(operations_, directories))}};
    }
    if (name == "get_dependencies") {
        if (!dependencies_) return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(Json{{"dependencies", Json::array()}})}};
        return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(dependencies_())}};
    }
    if (name == "install_dependencies") {
        if (!installer_) throw Error(ErrorCode::MethodExecution, "dependency installation is unavailable");
        const auto arguments = request.at("params").value("arguments", Json::object());
        if (!arguments.value("allow_network", false))
            throw Error(ErrorCode::InvalidArgument, "install_dependencies requires allow_network=true");
        return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(installer_(arguments))}};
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
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "get_plugins" || name == "get_modules" || name == "get_operations" || name == "get_operation" || name == "run_operation") {
        const auto arguments = request.at("params").value("arguments", Json::object());
        const auto entries = streamfind::catalogue::entries_json();
        try {
            if (name == "run_operation") {
                const auto operation_id = arguments.at("operation").get<std::string>();
                if (!operations_.find(operation_id)) throw Error(ErrorCode::InvalidArgument, "operation not found: " + operation_id);
                const auto project_path = path_from_utf8(arguments.at("project_path").get<std::string>());
                auto operation_arguments = arguments.value("arguments", Json::object());
                const auto operation_instance = arguments.contains("operation_instance")
                    ? detail::operation_instance_id(arguments.at("operation_instance")) : std::string{};
                const auto inputs = arguments.value("inputs", Json(nullptr));
                const auto attachment = service::attach_project(project_path);
                const auto workflow = service::get_workflow(attachment);
                const auto effective_instance = detail::resolve_operation_instance(
                    workflow, operation_id, operation_instance);
                if (operation_arguments.empty() && workflow.is_object()) {
                    for (const auto &node : workflow.value("operations", Json::array())) {
                        const auto node_id = node.value("id", Json(nullptr));
                        const auto matches_instance = node_id.is_string()
                            ? node_id.get<std::string>() == effective_instance
                            : node_id.is_number_integer() &&
                              std::to_string(node_id.get<int>()) == effective_instance;
                        if (matches_instance) {
                            operation_arguments = node.value("parameters", Json::object());
                            break;
                        }
                    }
                }
                auto accepted = service::start_operation(attachment, operation_id,
                                                         operation_arguments,
                                                         effective_instance, inputs);
                accepted["message"] = "Operation accepted by the service. Poll get_workflow_execution with this operation_instance for status, then inspect get_result_inventory.";
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(std::move(accepted))}};
            }
            Json result = Json::array();
            std::set<std::string> values;
            if (entries) for (const auto &entry : *entries) {
                if (!detail::is_executable_operation(entry)) continue;
                const auto plugin = entry.value("plugin", "");
                if (name != "get_plugins" && name != "get_operation" && plugin != arguments.value("plugin", "")) continue;
                if (name == "get_plugins") values.insert(plugin);
                else if (name == "get_modules") values.insert(entry.value("module_id", ""));
                else if (name == "get_operations" &&
                         (arguments.value("module", "").empty() || entry.value("module_id", "") == arguments.value("module", "")) &&
                         detail::matches_search(entry, arguments.value("search", "")))
                    result.push_back(detail::operation_summary(entry));
                else if (name == "get_operation" && entry.value("canonical_id", "") == arguments.value("operation", ""))
                    result.push_back(entry);
            }
            if (name == "get_plugins" || name == "get_modules")
                for (const auto &value : values) result.push_back(value);
            if (name == "get_operation" && result.empty())
                throw Error(ErrorCode::InvalidArgument,
                            "operation not found: " + arguments.value("operation", ""));
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"content", Json::array({{{"type", "text"}, {"text", result.dump()}}})}}}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    const auto command = detail::command(name);
    const auto operation = operations_.find(name);
    if (!command && operation) {
        const auto arguments = request.at("params").value("arguments", Json::object());
        try {
            if (!arguments.contains("project_path")) {
                throw Error(ErrorCode::InvalidArgument, "Plugin operations require project_path");
            }
            const auto project_path = path_from_utf8(arguments.at("project_path").get<std::string>());
            const auto attachment = service::attach_project(project_path);
            const auto workflow = service::get_workflow(attachment);
            Json parameters = arguments;
            parameters.erase("project_path");
            parameters.erase("plugin");
            const auto inputs = parameters.value("inputs", Json(nullptr));
            const auto operation_instance = parameters.contains("operation_instance")
                ? detail::operation_instance_id(parameters.at("operation_instance")) : std::string{};
            parameters.erase("inputs");
            parameters.erase("operation_instance");
            const auto effective_instance = detail::resolve_operation_instance(
                workflow, name, operation_instance);
            if (parameters.empty() && workflow.is_object()) {
                for (const auto &node : workflow.value("operations", Json::array())) {
                    const auto node_id = node.value("id", Json(nullptr));
                    const auto matches_instance = node_id.is_string()
                        ? node_id.get<std::string>() == effective_instance
                        : node_id.is_number_integer() &&
                          std::to_string(node_id.get<int>()) == effective_instance;
                    if (matches_instance) {
                        parameters = node.value("parameters", Json::object());
                        break;
                    }
                }
            }
            auto accepted = service::start_operation(attachment, name, parameters,
                                                     effective_instance, inputs);
            accepted["message"] = "Operation accepted by the service. Poll get_workflow_execution with this operation_instance for status, then inspect get_result_inventory.";
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(std::move(accepted))}};
        } catch (const std::exception &error) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}}; }
    }

    if (name == "validate_workflow" || name == "set_workflow") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            if (!arguments.contains("project_path") ||
                (name == "set_workflow" && !arguments.contains("workflow")))
                throw Error(ErrorCode::InvalidArgument,
                            name == "set_workflow"
                                ? "Workflow update requires project_path and workflow"
                                : "Workflow validation requires project_path");
            const auto project_path = arguments.at("project_path").get<std::string>();
            const auto attachment = service::attach_project(path_from_utf8(project_path));
            const auto workflow = arguments.contains("workflow")
                ? arguments.at("workflow") : Json(nullptr);
            const Json result = name == "set_workflow"
                ? service::save_workflow(attachment, workflow)
                : service::validate_workflow(attachment, workflow);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"content", Json::array({{{"type", "text"}, {"text", result.dump()}}})}}}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "run_workflow") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            if (!arguments.contains("project_path"))
                throw Error(ErrorCode::InvalidArgument, "Workflow execution requires project_path");
            const auto project_path = arguments.at("project_path").get<std::string>();
            const auto attachment = service::attach_project(path_from_utf8(project_path));
            Json response = service::start_workflow(
                attachment, detail::requested_execution_mode(arguments));
            response["workflow"] = service::get_workflow(attachment);
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::workflow_result(response)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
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
            if (name == "set_scheduler_settings") {
                if (!arguments.contains("scheduler_settings") ||
                    !arguments.at("scheduler_settings").is_object() ||
                    !arguments.contains("configuration_revision") ||
                    !arguments.at("configuration_revision").is_number_integer() ||
                    arguments.at("configuration_revision").is_number_unsigned() &&
                        arguments.at("configuration_revision").get<std::uint64_t>() >
                            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
                    arguments.at("configuration_revision").get<std::int64_t>() < 1)
                    throw Error(ErrorCode::InvalidArgument,
                                "Scheduler settings update requires an object and a positive integer configuration_revision");
            }
            if (name == "get_scheduler_state") {
                const auto validate_page_value = [&arguments](const char *field,
                                                               std::uint64_t maximum) {
                    if (!arguments.contains(field)) return;
                    const auto &value = arguments.at(field);
                    if (!value.is_number_integer() ||
                        value.is_number_unsigned() && value.get<std::uint64_t>() > maximum ||
                        !value.is_number_unsigned() &&
                            (value.get<std::int64_t>() < 0 ||
                             static_cast<std::uint64_t>(value.get<std::int64_t>()) > maximum))
                        throw Error(ErrorCode::InvalidArgument,
                                    std::string(field) + " must be a nonnegative integer in range");
                };
                validate_page_value("history_limit", 1000);
                validate_page_value("history_offset", std::numeric_limits<std::size_t>::max());
            }
            if (name == "create") {
                const auto attachment = service::create_project(
                    path_from_utf8(project_path), arguments.value("workflow_metadata", Json::object()));
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::get_project(attachment))}};
            }
            const auto attachment = service::attach_project(path_from_utf8(project_path));
            if (name == "get_scheduler_state") {
                const auto history_limit = arguments.value("history_limit", std::size_t{100});
                const auto history_offset = arguments.value("history_offset", std::size_t{0});
                if (history_limit == 0 || history_limit > 1000)
                    throw Error(ErrorCode::InvalidArgument, "history_limit must be between 1 and 1000");
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(
                    service::get_scheduler_state(attachment, history_limit, history_offset))}};
            }
            if (name == "describe")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::get_project(attachment))}};
            if (name == "get_project_plugins")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::get_project(attachment).value("plugins", Json::array()))}};
            if (name == "get_scheduler_settings") {
                const auto configuration = service::get_project_configuration(attachment);
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(Json{
                    {"scheduler_settings", configuration.value("scheduler", Json::object())},
                    {"configuration_revision", configuration.value("configuration_revision", std::int64_t{0})}})}};
            }
            if (name == "set_scheduler_settings") {
                const Json configuration{{"configuration_schema_version", 2},
                                         {"scheduler", arguments.at("scheduler_settings")}};
                const auto saved = service::set_project_configuration(
                    attachment, configuration, arguments.at("configuration_revision").get<std::int64_t>());
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(Json{
                    {"scheduler_settings", saved.value("scheduler", Json::object())},
                    {"configuration_revision", saved.value("configuration_revision", std::int64_t{0})}})}};
            }
            if (name == "get_workflow_metadata")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::get_workflow(attachment).value("metadata", Json::object()))}};
            if (name == "set_workflow_metadata") {
                if (!arguments.contains("workflow_metadata") || !arguments.contains("definition_revision"))
                    throw Error(ErrorCode::InvalidArgument, "Workflow metadata update requires workflow_metadata and definition_revision");
                auto workflow = service::get_workflow(attachment);
                if (workflow.value("definition_revision", 0) != arguments.at("definition_revision").get<int>())
                    throw Error(ErrorCode::InvalidArgument, "Workflow definition revision is stale; call get_workflow and retry with the current revision");
                workflow["metadata"] = arguments.at("workflow_metadata");
                const auto saved = service::save_workflow(attachment, workflow);
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(saved.value("workflow", Json::object()).value("metadata", Json::object()))}};
            }
            if (name == "get_audit_trail")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::get_audit_trail(attachment))}};
            if (name == "validate")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::validate_workflow(attachment))}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "add_operation" || name == "connect_operations") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto attachment = service::attach_project(path_from_utf8(arguments.at("project_path").get<std::string>()));
            auto workflow = service::get_workflow(attachment);
            if (name == "add_operation") {
                if (arguments.contains("operation_id"))
                    throw Error(ErrorCode::InvalidArgument, "operation_id is assigned automatically; omit it");
                const auto operation_id = detail::next_workflow_operation_id(workflow);
                workflow["operations"].push_back({
                    {"id", operation_id},
                    {"operation", arguments.at("operation")},
                    {"parameters", arguments.value("parameters", Json::object())},
                    {"inputs", arguments.value("inputs", Json::object())},
                    {"position", arguments.value("position", Json::object())}});
            } else {
                workflow["connections"].push_back({
                    {"source_operation", arguments.at("source_operation")},
                    {"source_port", arguments.at("source_port")},
                    {"target_operation", arguments.at("target_operation")},
                    {"target_port", arguments.at("target_port")}});
            }
            auto saved = service::save_workflow(attachment, workflow);
            if (name == "add_operation" && saved.is_object())
                saved["assigned_operation_id"] = workflow.at("operations").back().at("id");
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(saved)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "copy") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto attachment = service::attach_project(path_from_utf8(arguments.at("project_path").get<std::string>()));
            const auto result = service::copy_project(
                attachment, path_from_utf8(arguments.at("destination_project_path").get<std::string>()));
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(result)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "get_workflow_execution" || name == "transition_execution" ||
        name == "cancel_execution") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto project_path = arguments.at("project_path").get<std::string>();
            const auto attachment = service::attach_project(path_from_utf8(project_path));
            if (name == "cancel_execution")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::cancel_workflow(attachment))}};
            if (name == "transition_execution") {
                const auto status = arguments.at("status").get<std::string>();
                if (status == "running")
                    service::start_workflow(attachment,
                                            detail::requested_execution_mode(arguments));
                else if (status == "cancelling" || status == "cancelled")
                    service::cancel_workflow(attachment);
                else
                    throw Error(ErrorCode::InvalidArgument,
                                "transition_execution status must be running, cancelling, or cancelled");
            }
            // The old execution rows are replaced by the service-owned
            // workflow snapshot, which includes run, worker, progress, and
            // cancellation state without reopening the project database.
            auto snapshot = name == "get_workflow_execution" && arguments.contains("operation_instance")
                ? service::operation_snapshot(attachment,
                    detail::operation_instance_id(arguments.at("operation_instance")))
                : service::workflow_snapshot(attachment);
            snapshot["execution_model"] = "service_runtime";
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(snapshot)}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "close") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto attachment = service::attach_project(path_from_utf8(arguments.at("project_path").get<std::string>()));
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(service::close_project(attachment))}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
        }
    }
    if (name == "get_workflow" || name == "get_result_inventory" ||
        name == "get_current_result_inventory" || name == "request_result" ||
        name == "resolve_operation_inputs") {
        try {
            const auto arguments = request.at("params").value("arguments", Json::object());
            const auto attachment = service::attach_project(path_from_utf8(arguments.at("project_path").get<std::string>()));
            if (name == "get_workflow")
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(service::get_workflow(attachment))}};
            if (name == "resolve_operation_inputs")
                return {{"jsonrpc", "2.0"}, {"id", id}, {"result", detail::operation_result(
                    service::resolve_workflow_inputs(attachment,
                        detail::operation_instance_id(arguments.at("operation_id"))))}};

            auto inventory = name == "get_current_result_inventory"
                ? service::get_current_results(attachment)
                : service::get_results(attachment);
            if (name == "get_result_inventory" || name == "get_current_result_inventory") {
                for (auto &result : inventory) result.erase("payload");
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(inventory)}};
            }

            const bool include_data = arguments.value("include_data", false);
            Json selected = Json::array();
            for (const auto &result : inventory) {
                if (arguments.contains("result_id") &&
                    result.value("result_id", "") != arguments.at("result_id").get<std::string>()) continue;
                if (arguments.contains("operation") &&
                    result.value("producer_operation", "") != arguments.at("operation").get<std::string>()) continue;
                if (arguments.contains("operation_instance") &&
                    result.value("producer_instance", "") != detail::operation_instance_id(arguments.at("operation_instance"))) continue;
                if (arguments.contains("output_port") &&
                    result.value("output_port_id", result.value("contract_id", "")) !=
                        arguments.at("output_port").get<std::string>()) continue;
                if (arguments.contains("workflow_revision") &&
                    result.at("workflow_revision") != arguments.at("workflow_revision")) continue;
                auto descriptor = result;
                if (!include_data) descriptor.erase("payload");
                selected.push_back(std::move(descriptor));
            }
            if (!include_data)
                return {{"jsonrpc", "2.0"}, {"id", id},
                        {"result", detail::operation_result(selected)}};
            if (selected.size() != 1)
                throw Error(ErrorCode::InvalidArgument,
                            "include_data requires exactly one result selector; provide result_id, operation_instance, or output_port");
            auto result = selected.front();
            if (result.value("representation", "") == "table") {
                if (!arguments.contains("columns") || !arguments.at("columns").is_array() ||
                    arguments.at("columns").empty())
                    throw Error(ErrorCode::InvalidArgument,
                                "table include_data requires an explicit non-empty columns array");
                for (const auto &column : arguments.at("columns"))
                    if (!column.is_string() || column.get<std::string>().empty())
                        throw Error(ErrorCode::InvalidArgument,
                                    "table columns must contain non-empty strings");
                Json query{{"result_id", result.value("result_id", "")},
                           {"mode", "page"},
                           {"columns", arguments.at("columns")},
                           {"limit", std::clamp(arguments.value("limit", 1000), 1, 10000)},
                           {"offset", std::max(arguments.value("offset", 0), 0)}};
                if (arguments.contains("filters")) query["filters"] = arguments.at("filters");
                const auto data = service::get_result_data(attachment, query);
                result["data"] = data.value("rows", Json::array());
                result["columns"] = data.value("columns", Json::array());
                result["row_count"] = data.value("total_rows", 0);
                result["limit"] = data.value("limit", arguments.value("limit", 1000));
                result["offset"] = data.value("offset", arguments.value("offset", 0));
                result["returned_rows"] = data.value("returned_rows", result["data"].size());
                result["has_more"] = data.value("has_more", false);
            } else if (result.value("representation", "") == "json") {
                if (result.value("status", "") != "published")
                    throw Error(ErrorCode::MethodExecution,
                                result.value("availability_error", "Result is unavailable"));
                const auto data = service::get_result_data(
                    attachment, Json{{"result_id", result.value("result_id", std::string{})}});
                if (!data.is_object() || !data.contains("payload"))
                    throw Error(ErrorCode::MethodExecution,
                                "The selected JSON result did not return a payload.");
                result["data"] = data.at("payload");
            }
            result.erase("payload");
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", detail::operation_result(Json::array({std::move(result)}))}};
        } catch (const std::exception &error) {
            return {{"jsonrpc", "2.0"}, {"id", id},
                    {"result", {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", error.what()}}})}}}};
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
