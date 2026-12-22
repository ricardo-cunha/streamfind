#include <iostream>
#include <algorithm>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

#include "streamfind/mcp.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/catalogue_binding.hpp"
#include "streamfind/api.hpp"

namespace streamfind::mcp_schema_contract {

const Json &tool_named(const Json &tools, const std::string &name) {
    for (const auto &tool : tools) {
        if (tool.value("name", "") == name) return tool;
    }
    std::string available;
    for (const auto &tool : tools) available += tool.value("name", "") + " ";
    throw std::runtime_error("MCP schema contract: missing tool " + name +
                             "; available: " + available);
}

const Json &semantic_command_named(const Json &entries, const std::string &name) {
    for (const auto &entry : entries) {
        if (entry.value("kind", "") == "command" &&
            entry.value("canonical_id", "") == name)
            return entry;
    }
    throw std::runtime_error("MCP schema contract: missing semantic command " + name);
}

void require_node_reference(const Json &schema, const std::string &field) {
    const auto &type = schema.at("properties").at(field).at("type");
    if (type != "integer") {
        throw std::runtime_error("MCP schema contract: " + field +
                                 " must advertise an integer workflow node ID");
    }
}

Json normalized_schema(Json schema) {
    if (schema.is_object()) {
        for (const auto *annotation : {"description", "title", "default", "examples"})
            schema.erase(annotation);
        for (auto &[key, value] : schema.items()) {
            (void)key;
            value = normalized_schema(std::move(value));
        }
    } else if (schema.is_array()) {
        for (auto &value : schema) value = normalized_schema(std::move(value));
    }
    return schema;
}

Json mcp_schema(Json schema) {
    if (schema.is_object()) {
        if (schema.value("type", std::string{}) == "json") schema["type"] = "object";
        for (auto &[key, value] : schema.items()) {
            (void)key;
            value = mcp_schema(std::move(value));
        }
    } else if (schema.is_array()) {
        for (auto &value : schema) value = mcp_schema(std::move(value));
    }
    return schema;
}

std::string route_from_cli_syntax(const std::string &syntax) {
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

void run() {
    mcp::Session session;
    const auto initialized = session.handle({{"jsonrpc", "2.0"},
                                             {"method", "initialized"}});
    if (!initialized.is_null()) {
        throw std::runtime_error("MCP schema contract: initialized notification must not return a response");
    }

    const auto response = session.handle({{"jsonrpc", "2.0"}, {"id", 1},
                                          {"method", "tools/list"}});
    const auto &tools = response.at("result").at("tools");
    const auto direct_operation_response = session.handle({{"jsonrpc", "2.0"}, {"id", 90},
        {"method", "tools/call"}, {"params", {{"name", "streamfind.inputs.select_paths"},
        {"arguments", Json::object()}}}});
    if (!direct_operation_response.contains("error") ||
        direct_operation_response.at("error").value("code", 0) != -32602)
        throw std::runtime_error("MCP schema contract: operation IDs must be invoked only through the generic run_operation tool");
    const auto unavailable_service_response = session.handle({{"jsonrpc", "2.0"}, {"id", 91},
        {"method", "tools/call"}, {"params", {{"name", "ensure_service"},
        {"arguments", Json::object()}}}});
    if (!unavailable_service_response.at("result").value("isError", false) ||
        unavailable_service_response.at("result").at("content").at(0).at("text") !=
            "service lifecycle is unavailable in this MCP session")
        throw std::runtime_error("MCP schema contract: ensure_service must report when no lifecycle adapter is configured");
    bool service_ensurer_called = false;
    mcp::Session service_session(mcp::operations(), {}, {}, {}, [&service_ensurer_called] {
        service_ensurer_called = true;
        return Json{{"status", "started"}, {"started", true},
                    {"endpoint", "http://127.0.0.1:8787"}, {"health", "healthy"}};
    });
    const auto ensured_service_response = service_session.handle({{"jsonrpc", "2.0"}, {"id", 92},
        {"method", "tools/call"}, {"params", {{"name", "ensure_service"},
        {"arguments", Json::object()}}}});
    if (!service_ensurer_called || ensured_service_response.at("result").at("content").at(0)
            .at("text").get<std::string>().find("\"status\":\"started\"") == std::string::npos)
        throw std::runtime_error("MCP schema contract: ensure_service must invoke its lifecycle adapter and return the result");
    const auto semantic_entries = catalogue::entries_json();
    if (!semantic_entries)
        throw std::runtime_error("MCP schema contract: semantic catalogue is unavailable");
    std::set<std::string> execution_plugins;
    for (const auto &entry : *semantic_entries) {
        if (entry.value("kind", std::string{}) != "operation" ||
            entry.at("interface").value("invocation_model", std::string{}) == "workflow_boundary") continue;
        const auto id = entry.value("canonical_id", std::string{});
        auto execution_ids = [](const Json &ports) {
            std::set<std::string> ids;
            for (const auto &port : ports)
                if (port.at("schema").value("type", std::string{}) == "execution")
                    ids.insert(port.at("id").get<std::string>());
            return ids;
        };
        const auto inputs = execution_ids(entry.at("input_ports"));
        const auto outputs = execution_ids(entry.at("output_ports"));
        const std::set<std::string> expected_outputs = id == "streamfind.controls.if"
            ? std::set<std::string>{"true", "false"} : std::set<std::string>{"next"};
        if (inputs != std::set<std::string>{"execution"} || outputs != expected_outputs)
            throw std::runtime_error("MCP schema contract: invalid execution ports for " + id);
        execution_plugins.insert(entry.value("plugin", std::string{}));
    }
    for (const auto *plugin : {"core", "mass_spec", "raman", "sensors", "statistics"})
        if (!execution_plugins.contains(plugin))
            throw std::runtime_error(std::string("MCP schema contract: missing execution coverage for ") + plugin);
    auto operation_named = [&](const std::string &id) -> const Json & {
        const auto found = std::find_if(semantic_entries->begin(), semantic_entries->end(),
            [&](const Json &entry) { return entry.value("canonical_id", std::string{}) == id; });
        if (found == semantic_entries->end()) throw std::runtime_error("Missing operation " + id);
        return *found;
    };
    const auto &array_input = operation_named("streamfind.inputs.real_array_value");
    if (array_input.value("plugin", std::string{}) != "core" ||
        array_input.value("module_id", std::string{}) != "core.inputs" ||
        array_input.value("operation_class", std::string{}) != "https://streamfind.dev/vocabulary#input" ||
        array_input.value("operation_role", std::string{}) != "input")
        throw std::runtime_error("Catalogue lost core input ownership or semantic class");
    const auto &array_parameters = array_input.at("parameters");
    for (const auto &[name, kind] : {std::pair{"pref_label", "label"}, std::pair{"definition", "definition"}}) {
        const auto parameter = std::find_if(array_parameters.begin(), array_parameters.end(),
            [&](const Json &item) { return item.value("name", "") == name; });
        if (parameter == array_parameters.end() || parameter->value("output_context_kind", "") != kind)
            throw std::runtime_error("Catalogue lost output context metadata");
    }
    for (const auto *type : {"table", "string", "integer", "real", "boolean",
                             "string_array", "integer_array", "real_array", "boolean_array"}) {
        const auto &create = operation_named(std::string("streamfind.variables.create_") + type);
        if (create.value("variable_action", std::string{}) != "create" ||
            create.value("execution_effect", std::string{}) != "workflow_state_write" ||
            create.value("cacheable", true))
            throw std::runtime_error("Catalogue lost variable creation metadata");
        for (const bool write : {false, true}) {
            const auto &entry = operation_named(std::string("streamfind.variables.") +
                (write ? "set_" : "get_") + type);
            if (entry.value("variable_action", std::string{}) != (write ? "set" : "get") ||
                entry.value("operation_class", std::string{}) != "https://streamfind.dev/vocabulary#variable" ||
                entry.value("execution_effect", std::string{}) !=
                    (write ? "workflow_state_write" : "workflow_state_read") ||
                entry.value("inherit_input_context", false) != write ||
                entry.value("cacheable", true) ||
                entry.value("retry_safety", std::string{}) != "safe")
                throw std::runtime_error("Catalogue lost workflow variable execution metadata: " +
                                         entry.at("canonical_id").get<std::string>());
        }
    }
    OperationRegistry branch_registry;
    for (const auto *id : {"streamfind.inputs.boolean_value", "mass_spec.base.read_mass_spec_files"})
        branch_registry.register_operation(Operation(catalogue::operation_definition(operation_named(id))));
    const auto plugin_branch = Workflow::from_json({
        {"metadata", {{"name", "Native plugin branch"}, {"description", "Validate a native plugin execution branch."},
            {"workflow_id", "native-plugin-branch"}, {"schema_version", 3}, {"version", 1}, {"definition_revision", 1}}},
        {"operations", Json::array({
            Json{{"id", 1}, {"operation", "streamfind.inputs.boolean_value"},
                 {"parameters", {{"value", false}}}},
            Json{{"id", 3}, {"operation", "mass_spec.base.read_mass_spec_files"},
                 {"parameters", {{"source_paths", Json::array({"sample.mzML"})}}}}})},
        {"connections", Json::array()},
        {"conditional_calls", Json::array({Json{{"id", 2},
            {"condition", {{"source_operation", 1}, {"source_port", "value"}}}}})},
        {"control_connections", Json::array({Json{{"source_operation", 2}, {"source_port", "true"},
            {"target_operation", 3}, {"target_port", "execution"}}})}});
    plugin_branch.validate(branch_registry);
    const auto for_each = std::find_if(semantic_entries->begin(), semantic_entries->end(),
        [](const Json &entry) {
            return entry.value("canonical_id", std::string{}) == "streamfind.controls.for_each";
        });
    if (for_each == semantic_entries->end() ||
        for_each->value("kind", std::string{}) != "operation" ||
        for_each->value("executable", true) ||
        for_each->value("module_label", std::string{}) != "Controls" ||
        for_each->value("label", std::string{}) != "For each" ||
        for_each->value("definition", std::string{}).empty() ||
        for_each->at("interface").value("invocation_model", std::string{}) != "workflow_construct" ||
        for_each->at("interface").value("guidance", std::string{}).empty() ||
        std::none_of(for_each->at("input_ports").begin(), for_each->at("input_ports").end(),
            [](const Json &port) { return port.value("id", std::string{}) == "input:items"; }))
        throw std::runtime_error("MCP schema contract: For each must be an ontology-described non-executable workflow construct");
    const auto controls_operations = catalogue::query_operations(
        "get_operations", Json{{"plugin", "core"}, {"module", "core.controls"}});
    const auto for_each_summary = std::find_if(controls_operations.begin(), controls_operations.end(),
        [](const Json &entry) {
            return entry.value("canonical_id", std::string{}) == "streamfind.controls.for_each";
        });
    if (for_each_summary == controls_operations.end())
        throw std::runtime_error("MCP schema contract: get_operations must include the structural For each construct");
    const auto for_each_definition = catalogue::query_operations(
        "get_operation", Json{{"operation", "streamfind.controls.for_each"}});
    if (for_each_definition.size() != 1 ||
        for_each_definition.at(0).at("interface").value("guidance", std::string{}).find("does not automatically collect") == std::string::npos)
        throw std::runtime_error("MCP schema contract: get_operation must return For each usage guidance from semantics");
    const auto mrm_calibration = std::find_if(semantic_entries->begin(), semantic_entries->end(),
        [](const Json &entry) {
            return entry.value("kind", std::string{}) == "operation" &&
                   entry.value("canonical_id", std::string{}) ==
                       "mass_spec.chromatograms.mrm_calibration";
        });
    if (mrm_calibration == semantic_entries->end())
        throw std::runtime_error("MCP schema contract: MRM calibration operation is missing");
    const auto parameter = std::find_if(mrm_calibration->at("parameters").begin(), mrm_calibration->at("parameters").end(),
        [](const Json &item) { return item.value("name", std::string{}) == "mrm_quantification_method"; });
    const Json expected_order = {
        "target_id", "role", "internal_standard_id", "rt", "rt_tolerance", "response_metric",
        "normalization", "regression_model", "weighting", "intercept_mode", "replicate_mode",
        "quantifier_polarity", "quantifier_precursor_mz", "quantifier_product_mz",
        "quantifier_mz_tolerance_ppm", "qualifier_polarity", "qualifier_precursor_mz",
        "qualifier_product_mz", "qualifier_mz_tolerance_ppm", "expected_ratio", "ratio_tolerance",
        "enabled"};
    if (parameter == mrm_calibration->at("parameters").end() ||
        parameter->at("schema").value("x-streamfind-property-order", Json::array()) != expected_order)
        throw std::runtime_error("MCP schema contract: MRM calibration method parameter lost its ontology column order");
    const auto registered_ids = api::registered_command_ids();
    for (const auto *name : {"get_result_inventory", "get_current_result_inventory", "request_result"}) {
        const auto &output = tool_named(tools, name).at("outputSchema");
        const auto &results = output.at("properties").at("results");
        if (output.at("type") != "object" ||
            output.at("required") != Json::array({"result_count", "results"}) ||
            output.at("properties").at("result_count").at("type") != "integer" ||
            results != mcp_schema(semantic_command_named(*semantic_entries, name).at("result").at("schema")) ||
            !results.contains("type") || results.value("type", std::string{}) != "array" ||
            !results.contains("items") || !results.at("items").contains("type") ||
            results.at("items").value("type", std::string{}) != "object")
            throw std::runtime_error(std::string("Invalid MCP result list schema for ") + name + ": " + output.dump());
    }
    const std::set<std::string> registered(registered_ids.begin(), registered_ids.end());
    if (registered.size() != registered_ids.size())
        throw std::runtime_error("MCP schema contract: shared API registry contains duplicate command IDs");
    for (const auto &name : registered) {
        const auto semantic = std::find_if(semantic_entries->begin(), semantic_entries->end(),
            [&name](const Json &entry) {
                return entry.value("kind", std::string{}) == "command" &&
                       entry.value("canonical_id", std::string{}) == name;
            });
        if (semantic == semantic_entries->end())
            throw std::runtime_error("MCP schema contract: API registry command has no semantic entry: " + name);
    }
    for (const auto &tool : tools) {
        const auto name = tool.value("name", std::string{});
        const auto semantic = std::find_if(semantic_entries->begin(), semantic_entries->end(),
            [&name](const Json &entry) {
                return entry.value("mcp", Json::object()).value("name", std::string{}) == name;
            });
        if (semantic == semantic_entries->end() ||
            semantic->value("label", std::string{}).empty() ||
            semantic->value("definition", std::string{}).empty() ||
            semantic->value("interface", Json::object()).value("category", std::string{}).empty() ||
            semantic->value("interface", Json::object()).value("guidance", std::string{}).empty() ||
            !semantic->contains("mcp") || !semantic->at("mcp").contains("input_schema") ||
            !tool.contains("inputSchema") || !tool.at("inputSchema").is_object() ||
            tool.value("description", std::string{}).empty() ||
            !tool.contains("_meta") || !tool.at("_meta").contains("streamfind")) {
            throw std::runtime_error("MCP schema contract: exposed tool lacks a semantic definition, schema, or guidance: " + name);
        }
        std::string semantic_description = semantic->value("label", std::string{}) + ": " +
                                           semantic->value("definition", std::string{});
        const auto guidance = semantic->at("interface").value("guidance", std::string{});
        if (!guidance.empty()) semantic_description += " Guidance: " + guidance;
        if (tool.value("description", std::string{}) != semantic_description ||
            tool.at("_meta").at("streamfind") != semantic->at("interface")) {
            throw std::runtime_error("MCP schema contract: MCP description or guidance diverges from semantics: " + name);
        }
        if (!semantic->contains("result") ||
            !semantic->at("result").contains("schema") ||
            !semantic->at("result").at("schema").is_object() ||
            semantic->at("result").at("schema").empty()) {
            throw std::runtime_error("MCP schema contract: exposed tool lacks a semantic result contract: " + name);
        }
        if (normalized_schema(tool.at("inputSchema")) !=
            normalized_schema(semantic->at("mcp").at("input_schema"))) {
            throw std::runtime_error("MCP schema contract: MCP input schema diverges from its semantic definition: " + name +
                " actual=" + normalized_schema(tool.at("inputSchema")).dump() +
                " semantic=" + normalized_schema(semantic->at("mcp").at("input_schema")).dump());
        }
        if (semantic->value("kind", std::string{}) != "command")
            throw std::runtime_error("MCP schema contract: tools/list may contain only API commands: " + name);
    }
    for (const auto &entry : *semantic_entries) {
        if (entry.value("kind", std::string{}) != "operation") continue;
        if (entry.contains("mcp"))
            throw std::runtime_error("MCP schema contract: operation catalogue entries must not carry standalone MCP tool schemas: " +
                                     entry.value("canonical_id", std::string{}));
        const auto operation_name = entry.value("canonical_id", std::string{});
        if (std::any_of(tools.begin(), tools.end(), [&operation_name](const Json &tool) {
                return tool.value("name", std::string{}) == operation_name;
            }))
            throw std::runtime_error("MCP schema contract: plugin operations must not be advertised as individual tools: " + operation_name);
    }
    for (const auto &entry : *semantic_entries) {
        if (entry.value("kind", std::string{}) != "command") continue;
        const auto name = entry.value("mcp", Json::object()).value("name", std::string{});
        if (name.empty())
            throw std::runtime_error("MCP schema contract: API command has no semantic MCP name: " +
                                     entry.value("canonical_id", std::string{}));
        if (entry.value("label", std::string{}).empty() ||
            entry.value("definition", std::string{}).empty() ||
            entry.value("interface", Json::object()).value("category", std::string{}).empty() ||
            entry.value("interface", Json::object()).value("guidance", std::string{}).empty() ||
            !entry.contains("result") || !entry.at("result").contains("schema") ||
            !entry.at("result").at("schema").is_object() ||
            entry.at("result").at("schema").empty())
            throw std::runtime_error("MCP schema contract: API command is missing semantic category, guidance, or result: " + name);
        if (name == "create_workflow_execution" || name == "get_execution" ||
            name == "list_executions")
            continue; // Intentionally service-internal; see the command registry plan.
        if (name == "connect" || name.starts_with("dev_"))
            continue; // Session and embedded developer adapters own these command surfaces.
        if (name != "ensure_service" && !registered.contains(name))
            throw std::runtime_error("MCP schema contract: public command lacks a shared API handler binding: " + name);
        if (name != "ensure_service" && name != "dev_task_status" && name != "dev_task_cancel" &&
            !entry.at("interface").contains("cli_syntax"))
            throw std::runtime_error("MCP schema contract: public API command is missing its CLI mapping: " + name);
        if (name != "ensure_service" && entry.at("interface").contains("cli_syntax")) {
            const auto route = route_from_cli_syntax(
                entry.at("interface").at("cli_syntax").get<std::string>());
            if (route.empty())
                throw std::runtime_error("MCP schema contract: CLI syntax has no route tokens: " + name);
            if (api::command_from_cli_route(route) != api::command_from_string(name))
                throw std::runtime_error("MCP schema contract: CLI route resolves to a different API command: " +
                                         route + " -> " + name);
        }
        const auto count = std::count_if(tools.begin(), tools.end(), [&name](const Json &tool) {
            return tool.value("name", std::string{}) == name;
        });
        if (count != 1)
            throw std::runtime_error("MCP schema contract: public semantic command must be listed exactly once: " + name);
    }
    for (const auto *name : {"get_plugins", "get_modules", "get_operations", "get_operation",
                             "list_workflow_demos", "run_operation", "get_dependencies",
                             "install_dependencies", "ensure_service", "dev_doctor", "dev_list", "dev_inspect",
                             "dev_task_status", "dev_task_cancel", "dev_plugin_create",
                             "dev_plugin_add_operation", "dev_plugin_build", "dev_plugin_test",
                             "dev_plugin_validate", "dev_plugin_package", "dev_plugin_rebuild",
                             "dev_plugin_install", "dev_plugin_activate", "dev_viewer_create",
                             "dev_viewer_build", "dev_viewer_test", "dev_viewer_validate",
                             "dev_viewer_package", "dev_viewer_install", "dev_viewer_activate"}) {
        std::size_t matches = 0;
        const Json *matched = nullptr;
        for (const auto &candidate : tools) {
            if (candidate.value("name", "") == name) {
                ++matches;
                matched = &candidate;
            }
        }
        if (matches != 1 || matched == nullptr ||
            matched->value("description", std::string{}).empty() ||
            !matched->contains("inputSchema"))
            throw std::runtime_error(std::string("MCP schema contract: semantic command missing or duplicated: ") + name);
    }
    const auto &get_modules_schema = tool_named(tools, "get_modules").at("inputSchema");
    const auto &get_plugins_semantic = semantic_command_named(*semantic_entries, "get_plugins");
    const auto plugins_definition = get_plugins_semantic.value("definition", std::string{});
    const auto plugins_guidance = get_plugins_semantic.at("interface").value("guidance", std::string{});
    if (plugins_definition.find("package catalogue") == std::string::npos ||
        plugins_guidance.find("get_project_plugins") == std::string::npos ||
        plugins_guidance.find("get_modules") == std::string::npos)
        throw std::runtime_error("MCP schema contract: get_plugins must distinguish package providers from project workflow plugins and explain the next discovery call");
    const auto &project_plugins_semantic = semantic_command_named(*semantic_entries, "get_project_plugins");
    if (project_plugins_semantic.value("definition", std::string{}).find("persisted project workflow") == std::string::npos)
        throw std::runtime_error("MCP schema contract: get_project_plugins must describe workflow-specific plugin usage");
    if (get_modules_schema.at("required") != Json::array({"plugin"}))
        throw std::runtime_error("MCP schema contract: get_modules must require its plugin selector: " + get_modules_schema.dump());
    if (tool_named(tools, "get_modules").at("_meta").at("streamfind").value("cli_syntax", "") !=
        "streamfind catalogue modules --plugin <plugin>")
        throw std::runtime_error("MCP schema contract: command CLI mapping must be present in semantic metadata");
    if (tool_named(tools, "get_plugins").at("_meta").at("streamfind").value("cli_syntax", "") !=
            "streamfind catalogue plugins" ||
        tool_named(tools, "get_plugins").value("description", std::string{}).find("workflow") == std::string::npos)
        throw std::runtime_error("MCP schema contract: get_plugins must be semantically described and mapped to the CLI");
    const auto semantic_get_plugins = semantic_command_named(*semantic_entries, "get_plugins");
    if (tool_named(tools, "get_plugins").at("inputSchema") !=
            semantic_get_plugins.at("mcp").at("input_schema"))
        throw std::runtime_error("MCP schema contract: get_plugins schema must come directly from its semantic definition");
    const auto operation_response = session.handle({{"jsonrpc", "2.0"}, {"id", 3},
        {"method", "tools/call"}, {"params", {{"name", "get_operation"},
        {"arguments", {{"operation", "streamfind.inputs.select_paths"}}}}}});
    if (operation_response.contains("error") || !operation_response.contains("result") ||
        operation_response.at("result").value("isError", false))
        throw std::runtime_error("MCP schema contract: get_operation must remain the operation schema discovery path");
    const auto operation_documents = Json::parse(
        operation_response.at("result").at("content").at(0).at("text").get<std::string>());
    if (!operation_documents.is_array() || operation_documents.size() != 1)
        throw std::runtime_error("MCP schema contract: get_operation must return one matching catalogue entry");
    const auto &operation_document = operation_documents.at(0);
    if (operation_document.value("canonical_id", std::string{}) != "streamfind.inputs.select_paths" ||
        operation_document.value("asset_id", std::string{}) != "core.inputs.select_paths" ||
        operation_document.contains("mcp") ||
        std::none_of(operation_document.at("parameters").begin(),
                     operation_document.at("parameters").end(), [](const Json &parameter) {
                         return parameter.value("name", std::string{}) == "paths" &&
                                parameter.value("asset_id", std::string{}).rfind("core.", 0) == 0 &&
                                parameter.value("schema", Json::object()).value("type", std::string{}) == "array";
                     }))
        throw std::runtime_error("MCP schema contract: get_operation must return operation parameters without a standalone tool schema");
    const auto plugin_response = session.handle({{"jsonrpc", "2.0"}, {"id", 2},
        {"method", "tools/call"}, {"params", {{"name", "get_plugins"},
        {"arguments", Json::object()}}}});
    const auto plugin_tool_result = Json::parse(plugin_response.at("result").at("content").at(0).at("text").get<std::string>());
    const auto plugin_cli_result = api::run(api::command_from_string("get_plugins"),
                                            Json::object(), OperationRegistry{});
    if (plugin_tool_result != plugin_cli_result)
        throw std::runtime_error("MCP schema contract: get_plugins MCP and shared API results must agree");
    for (const auto *internal_command : {"create_workflow_execution", "get_execution",
                                        "list_executions", "get_project_configuration",
                                        "set_project_configuration"}) {
        bool rejected = false;
        try {
            (void)api::command_from_string(internal_command);
        } catch (const Error &) {
            rejected = true;
        }
        if (!rejected)
            throw std::runtime_error(std::string("MCP schema contract: internal command must not enter the public registry: ") +
                                     internal_command);
    }
    const auto rejects = [](api::ProjectCommand command, const Json &arguments) {
        try {
            (void)api::run(command, arguments, OperationRegistry{});
        } catch (const Error &) {
            return true;
        }
        return false;
    };
    if (!rejects(api::ProjectCommand::set_scheduler_settings,
                 {{"project_path", "not-opened.sf"},
                  {"scheduler_settings", {{"enabled", false}}},
                  {"configuration_revision", 1.5}}) ||
        !rejects(api::ProjectCommand::get_scheduler_state,
                 {{"project_path", "not-opened.sf"}, {"history_limit", 1.5}}) ||
        !rejects(api::ProjectCommand::set_workflow_metadata,
                 {{"project_path", "not-opened.sf"}, {"workflow_metadata", Json::object()},
                  {"definition_revision", 1.5}}) ||
        !rejects(api::ProjectCommand::request_result,
                 {{"project_path", "not-opened.sf"}, {"limit", 1.5}}))
        throw std::runtime_error("MCP schema contract: shared command API must reject fractional revision, history, and result paging inputs before service access");
    const auto &semantic_scheduler_set = semantic_command_named(*semantic_entries, "set_scheduler_settings");
    const auto &scheduler_set_properties =
        semantic_scheduler_set.at("mcp").at("input_schema").at("properties");
    if (!scheduler_set_properties.contains("configuration_revision") ||
        scheduler_set_properties.contains("scheduler_settings_revision"))
        throw std::runtime_error("MCP schema contract: scheduler revision wire name must be defined semantically");
    const auto &semantic_metadata_set = semantic_command_named(*semantic_entries, "set_workflow_metadata");
    const auto &metadata_set_properties =
        semantic_metadata_set.at("mcp").at("input_schema").at("properties");
    if (!metadata_set_properties.contains("workflow_metadata") ||
        !metadata_set_properties.contains("definition_revision"))
        throw std::runtime_error("MCP schema contract: workflow metadata wire names must be defined semantically");
    const auto &semantic_run_operation = semantic_command_named(*semantic_entries, "run_operation");
    const auto &run_operation_schema = tool_named(tools, "run_operation").at("inputSchema");
    if (!semantic_run_operation.at("mcp").at("input_schema").at("properties").contains("inputs") ||
        run_operation_schema.at("required") != Json::array({"operation", "project_path"}) ||
        run_operation_schema.at("properties").at("arguments").at("type") != "object" ||
        !run_operation_schema.at("properties").contains("inputs") ||
        !run_operation_schema.at("properties").contains("scope") ||
        !run_operation_schema.at("properties").contains("operation_instance") ||
        semantic_run_operation.value("definition", std::string{}).find("one generic command") == std::string::npos ||
        semantic_run_operation.at("interface").value("guidance", std::string{}).find("get_operation") == std::string::npos)
        throw std::runtime_error("MCP schema contract: run_operation must be the generic operation entry point with schema lookup guidance");
    const auto &get_operations_schema = tool_named(tools, "get_operations").at("inputSchema");
    if (get_operations_schema.at("required") != Json::array({"plugin"}) ||
        !get_operations_schema.at("properties").contains("module") ||
        !get_operations_schema.at("properties").contains("search"))
        throw std::runtime_error("MCP schema contract: get_operations filters must match the semantic contract");
    const auto &get_operation_schema = tool_named(tools, "get_operation").at("inputSchema");
    if (get_operation_schema.at("required") != Json::array({"operation"}))
        throw std::runtime_error("MCP schema contract: get_operation must require its canonical operation ID");
    const auto &dependencies_schema = tool_named(tools, "get_dependencies").at("inputSchema");
    if (dependencies_schema.at("properties").contains("operation"))
        throw std::runtime_error("MCP schema contract: global dependency inventory must not advertise an unused operation filter");
    const auto &install_schema = tool_named(tools, "install_dependencies").at("inputSchema");
    const auto &install_required = install_schema.at("required");
    if (std::find(install_required.begin(), install_required.end(), "dependency_ids") == install_required.end() ||
        std::find(install_required.begin(), install_required.end(), "allow_network") == install_required.end() ||
        !install_schema.at("properties").contains("allow_network"))
        throw std::runtime_error("MCP schema contract: dependency installation must require IDs and explicit network consent");
    const auto &dev_inspect_schema = tool_named(tools, "dev_inspect").at("inputSchema");
    if (dev_inspect_schema.at("required") != Json::array({"package"}) ||
        dev_inspect_schema.at("properties").at("target").at("enum") !=
            Json::array({"native", "viewer"}))
        throw std::runtime_error("MCP schema contract: developer inspection schema must match package target selection");
    if (tool_named(tools, "dev_inspect").at("inputSchema").at("properties").at("package").at("type") != "string")
        throw std::runtime_error("MCP schema contract: semantic path parameters must project to JSON Schema strings");
    if (tool_named(tools, "install_dependencies").at("inputSchema").at("properties").at("allow_network").value("const", Json(nullptr)) != true)
        throw std::runtime_error("MCP schema contract: dependency installation must semantically require explicit true consent");
    const auto &dev_plugin_build_schema = tool_named(tools, "dev_plugin_build").at("inputSchema");
    if (dev_plugin_build_schema.at("required") != Json::array({"plugin", "sdk"}) ||
        dev_plugin_build_schema.at("properties").at("async").at("type") != "boolean")
        throw std::runtime_error("MCP schema contract: native plugin build schema must expose its SDK and async option");

    const auto &run_workflow = tool_named(tools, "run_workflow").at("inputSchema");
    const auto &mode = run_workflow.at("properties").at("execution_mode");
    if (mode.at("enum") != Json::array({"detailed", "pipeline"}) ||
        mode.at("default") != "detailed" ||
        run_workflow.at("required") != Json::array({"project_path"})) {
        throw std::runtime_error("MCP schema contract: run_workflow execution mode schema is misaligned");
    }

    const auto &transition = tool_named(tools, "transition_execution").at("inputSchema");
    if (!transition.at("properties").contains("execution_mode") ||
        transition.at("required") != Json::array({"project_path", "status"})) {
        throw std::runtime_error("MCP schema contract: transition_execution mode must be optional and advertised");
    }

    const auto &workflow_execution =
        tool_named(tools, "get_workflow_execution").at("inputSchema");
    if (!workflow_execution.at("properties").contains("operation_instance") ||
        workflow_execution.at("properties").at("operation_instance").at("type") != "integer" ||
        workflow_execution.at("required") != Json::array({"project_path"})) {
        throw std::runtime_error(
            "MCP schema contract: operation status polling must accept an optional operation_instance");
    }

    const auto &set_workflow = tool_named(tools, "set_workflow").at("inputSchema");
    const auto &submitted_workflow = set_workflow.at("properties").at("workflow");
    if (submitted_workflow.at("required") !=
            Json::array({"metadata", "operations", "connections"}) ||
        submitted_workflow.at("properties").contains("schema_version") ||
        !submitted_workflow.at("properties").contains("subgraphs") ||
        !submitted_workflow.at("properties").contains("subgraph_calls") ||
        !submitted_workflow.at("properties").contains("conditional_calls") ||
        submitted_workflow.at("properties").at("conditional_calls").at("type") != "array" ||
        !submitted_workflow.at("properties").contains("for_each_calls") ||
        submitted_workflow.at("properties").at("for_each_calls").at("type") != "array" ||
        submitted_workflow.at("properties").at("metadata").at("required") !=
            Json::array({"name", "description", "schema_version", "workflow_id", "version", "definition_revision"}) ||
        submitted_workflow.at("properties").at("metadata").at("properties").at("definition_revision").at("type") != "integer") {
        throw std::runtime_error(
            "MCP schema contract: set_workflow must require the latest definition_revision");
    }

    const auto &create = tool_named(tools, "create");
    const auto &create_properties = create.at("inputSchema").at("properties");
    if (!create_properties.contains("workflow_metadata") ||
        create_properties.contains("metadata") ||
        create.at("inputSchema").at("required") != Json::array({"project_path"})) {
        throw std::runtime_error(
            "MCP schema contract: create must accept optional workflow metadata");
    }

    const auto &get_workflow_metadata = tool_named(tools, "get_workflow_metadata");
    const auto &set_workflow_metadata = tool_named(tools, "set_workflow_metadata");
    const auto &workflow_metadata_schema = set_workflow_metadata.at("inputSchema");
    if (workflow_metadata_schema.at("required") !=
            Json::array({"project_path", "workflow_metadata", "definition_revision"}) ||
        workflow_metadata_schema.at("properties").contains("metadata") ||
        workflow_metadata_schema.at("properties").at("workflow_metadata").at("required") !=
            Json::array({"name", "description"}) ||
        get_workflow_metadata.value("description", std::string{}).find("workflow definition") == std::string::npos ||
        set_workflow_metadata.value("description", std::string{}).find("preserving the operation graph") == std::string::npos) {
        throw std::runtime_error(
            "MCP schema contract: workflow metadata tools must be scoped and preserve workflow structure");
    }

    const auto &add = tool_named(tools, "add_operation").at("inputSchema");
    if (add.at("properties").contains("operation_id") ||
        add.at("required") != Json::array({"project_path", "operation"})) {
        throw std::runtime_error(
            "MCP schema contract: add_operation must omit operation_id and assign it automatically");
    }
    const auto &connect = tool_named(tools, "connect_operations").at("inputSchema");
    require_node_reference(connect, "source_operation");
    require_node_reference(connect, "target_operation");
    for (const auto &port : {"source_port", "target_port"}) {
        if (connect.at("properties").at(port).at("type") != "string") {
            throw std::runtime_error("MCP schema contract: semantic port IDs must remain strings");
        }
    }
    for (const auto *name : {"update_connection", "remove_connection"}) {
        const auto &required = tool_named(tools, name).at("inputSchema").at("required");
        if (std::find(required.begin(), required.end(), "definition_revision") == required.end())
            throw std::runtime_error(std::string("MCP schema contract: revision missing for ") + name);
    }
    for (const auto *name : {"update_operation", "remove_operation", "update_connection", "remove_connection"}) {
        const auto &tool = tool_named(tools, name);
        if (tool.value("description", std::string{}).empty() ||
            !tool.contains("inputSchema") ||
            tool.at("_meta").at("streamfind").value("cli_syntax", std::string{}).empty())
            throw std::runtime_error(std::string("MCP schema contract: workflow editing command is incomplete: ") + name);
    }

}

} // namespace streamfind::mcp_schema_contract

int main() {
    try {
        streamfind::mcp_schema_contract::run();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
