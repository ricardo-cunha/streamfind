#include "streamfind/project.hpp"
#include "streamfind/fingerprint.hpp"
#include "../support/tmp_projects.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace streamfind::workflow_bounded_iteration_contract_detail {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

ParameterDefinition parameter(const std::string &name, ParameterType type, bool required = true,
                              Json default_value = nullptr) {
    return {name, name, {type}, nullptr, required, std::move(default_value), Json::object(), ""};
}

OperationDefinition items_source(const Json &item_schema) {
    OperationDefinition definition;
    definition.id = "test.loop_items";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.parameters.definitions.push_back(parameter("values", ParameterType::json_value));
    definition.output_ports.push_back({"items", "test.path_array", "one", {"json"}, false,
        {{"type", "array"}, {"items", item_schema}}});
    return definition;
}

OperationDefinition table_body(const Json &item_schema) {
    OperationDefinition definition;
    definition.id = "test.loop_table";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    const auto item_type = item_schema.at("type").get<std::string>();
    require(item_type == "string" || item_type == "object", "unsupported test item type");
    definition.parameters.definitions.push_back(parameter(
        "item", item_type == "string" ? ParameterType::string : ParameterType::object));
    definition.parameters.definitions.push_back(parameter("index", ParameterType::integer, false, 0));
    definition.parameters.definitions.push_back(parameter("key", ParameterType::string, false, ""));
    definition.parameters.definitions.push_back(parameter("capture", ParameterType::string));
    definition.parameters.definitions.push_back(parameter("table_pref_label", ParameterType::string, false,
        "Configured table label"));
    definition.parameters.definitions.push_back(parameter("table_definition", ParameterType::string, false,
        "The table produced for the current item."));
    definition.parameters.definitions.push_back(parameter("echo_pref_label", ParameterType::string, false,
        "Configured value label"));
    definition.parameters.definitions.push_back(parameter("echo_definition", ParameterType::string, false,
        "The value produced for the current item."));
    auto &parameters = definition.parameters.definitions;
    parameters[parameters.size() - 4].output_context_kind = "label";
    parameters[parameters.size() - 4].output_context_port = "table";
    parameters[parameters.size() - 3].output_context_kind = "definition";
    parameters[parameters.size() - 3].output_context_port = "table";
    parameters[parameters.size() - 2].output_context_kind = "label";
    parameters[parameters.size() - 2].output_context_port = "echo";
    parameters[parameters.size() - 1].output_context_kind = "definition";
    parameters[parameters.size() - 1].output_context_port = "echo";
    definition.input_ports.push_back({"state", "table", "one", {"arrow-ipc-file"}, true,
                                      {{"type", "table"}}});
    definition.output_ports.push_back({"table", "table", "one", {"arrow-ipc-file"}, false,
                                       {{"type", "table"}}});
    definition.output_ports.push_back({"echo", "test.scalar", "one", {"json"}, false,
                                       {{"type", "string"}}});
    return definition;
}

OperationDefinition capture_source() {
    OperationDefinition definition;
    definition.id = "test.loop_capture";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.parameters.definitions.push_back(parameter("value", ParameterType::string));
    definition.output_ports.push_back({"capture", "test.scalar", "one", {"json"}, false,
                                       {{"type", "string"}}});
    return definition;
}

OperationDefinition table_seed() {
    OperationDefinition definition;
    definition.id = "test.loop_table_seed";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.output_ports.push_back({"table", "table", "one", {"arrow-ipc-file"}, false,
                                       {{"type", "table"}}});
    return definition;
}

OperationDefinition table_sink() {
    OperationDefinition definition;
    definition.id = "test.loop_sink";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.input_ports.push_back({"table", "table", "one", {"arrow-ipc-file"}, false,
                                      {{"type", "table"}}});
    definition.input_ports.push_back({"value", "test.scalar", "one", {"json"}, false,
                                      {{"type", "string"}}});
    return definition;
}

OperationDefinition side_effect() {
    OperationDefinition definition;
    definition.id = "test.loop_side_effect";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.execution_effect = "external_write";
    definition.retry_safety = "reconcile_uncertain";
    definition.execution_inputs.push_back({"execution", "execution_flow", "one", {}, true, {{"type", "execution"}}});
    return definition;
}

OperationDefinition table_variable(bool write) {
    auto definition = table_seed();
    definition.id = write ? "test.set_table" : "test.get_table";
    definition.name = definition.id;
    definition.operation_role = "variable";
    definition.variable_action = write ? "set" : "get";
    definition.execution_effect = write ? "workflow_state_write" : "workflow_state_read";
    definition.parameters.definitions.push_back(parameter("name", ParameterType::string));
    if (write) {
        definition.input_ports.push_back({"table", "table", "one", {"arrow-ipc-file"}, false,
                                          {{"type", "table"}}});
        definition.execution_outputs.push_back({"next", "execution_flow", "one", {}, true, {{"type", "execution"}}});
    }
    return definition;
}

OperationRegistry registry(const Json &item_schema = {{"type", "string"}}) {
    OperationRegistry operations;
    operations.register_operation(Operation(items_source(item_schema)));
    operations.register_operation(Operation(table_body(item_schema)));
    operations.register_operation(Operation(table_seed()));
    operations.register_operation(Operation(capture_source()));
    operations.register_operation(Operation(table_sink()));
    operations.register_operation(Operation(side_effect()));
    auto create = table_seed();
    create.id = "test.create_table";
    create.name = create.id;
    create.operation_role = "variable";
    create.variable_action = "create";
    create.execution_effect = "workflow_state_write";
    create.parameters.definitions.push_back(parameter("name", ParameterType::string));
    create.execution_outputs.push_back({"next", "execution_flow", "one", {}, true, {{"type", "execution"}}});
    operations.register_operation(Operation(std::move(create)));
    operations.register_operation(Operation(table_variable(false)));
    operations.register_operation(Operation(table_variable(true)));
    return operations;
}

Workflow workflow(const Json &items, std::size_t max_iterations = 4,
                  std::size_t max_work_items = 32, std::string key_field = {},
                  const Json &item_schema = {{"type", "string"}}, bool include_index_and_key = true,
                  Json key_values = nullptr) {
    Json loop = {{"id", 2}, {"subgraph_id", "read_one_table"}, {"version", 1},
                 {"max_iterations", max_iterations}, {"max_work_items", max_work_items},
                 {"empty_input_policy", "fail"}};
    if (!key_field.empty()) loop["key_field"] = std::move(key_field);
    if (!key_values.is_null()) loop["key_values"] = std::move(key_values);
    Json body_inputs = Json::array({
        {{"id", "item"}, {"schema", item_schema},
         {"targets", Json::array({{{"operation_id", 10}, {"target_port", "parameter:item"}}})}}});
    if (include_index_and_key) {
        body_inputs.push_back({{"id", "index"}, {"schema", {{"type", "integer"}}},
            {"targets", Json::array({{{"operation_id", 10}, {"target_port", "parameter:index"}}})}});
        body_inputs.push_back({{"id", "key"}, {"schema", {{"type", "string"}}},
            {"targets", Json::array({{{"operation_id", 10}, {"target_port", "parameter:key"}}})}});
    }
    body_inputs.push_back({{"id", "capture"}, {"schema", {{"type", "string"}}},
        {"targets", Json::array({{{"operation_id", 10}, {"target_port", "parameter:capture"}}})}});
    return Workflow::from_json({
        {"metadata", {{"name", "Bounded iteration contract"},
                       {"description", "Iterate ordered paths and return outputs from the last iteration."},
                       {"schema_version", 3}, {"workflow_id", "bounded-iteration-contract"},
                       {"version", 1}, {"definition_revision", 1}}},
        {"operations", Json::array({
            {{"id", 1}, {"operation", "test.loop_items"}, {"parameters", {{"values", items}}}},
            {{"id", 4}, {"operation", "test.loop_capture"}, {"parameters", {{"value", "sample-set"}}}},
            {{"id", 3}, {"operation", "test.loop_sink"}, {"parameters", Json::object()}}})},
        {"connections", Json::array({
            {{"source_operation", 1}, {"source_port", "items"},
             {"target_operation", 2}, {"target_port", "input:items"}},
            {{"source_operation", 4}, {"source_port", "capture"},
             {"target_operation", 2}, {"target_port", "input:capture"}},
            {{"source_operation", 2}, {"source_port", "output:table"},
             {"target_operation", 3}, {"target_port", "table"}},
            {{"source_operation", 2}, {"source_port", "output:echo"},
             {"target_operation", 3}, {"target_port", "value"}}})},
        {"subgraphs", Json::array({
            {{"id", "read_one_table"}, {"version", 1},
             {"inputs", std::move(body_inputs)},
        {"outputs", Json::array({
                 {{"id", "table"}, {"schema", {{"type", "table"}}},
                  {"pref_label", "Stale loop table label"}, {"definition", "Stale loop table definition."},
                  {"source_operation", 10}, {"source_port", "table"}},
                 {{"id", "echo"}, {"schema", {{"type", "string"}}},
                  {"pref_label", "Stale loop value label"}, {"definition", "Stale loop value definition."},
                  {"source_operation", 10}, {"source_port", "echo"}}})},
                 {"operations", Json::array({
                 {{"id", 10}, {"operation", "test.loop_table"}, {"parameters", {
                     {"table_pref_label", "Configured table label"},
                     {"table_definition", "The table produced for the current item."},
                     {"echo_pref_label", "Configured value label"},
                     {"echo_definition", "The value produced for the current item."}}}},
                 {{"id", 40}, {"operation", "test.loop_side_effect"}, {"parameters", Json::object()}}})},
             {"connections", Json::array()}}})},
        {"for_each_calls", Json::array({std::move(loop)})}});
}

struct Observation {
    Json result = Json::object();
    std::string failure;
    ErrorCode failure_code{ErrorCode::InvalidArgument};
    std::vector<std::string> paths;
    std::vector<std::string> captures;
    std::vector<std::string> table_states;
    std::vector<std::string> keys;
    std::vector<std::size_t> indices;
    std::vector<std::string> scopes;
    std::map<std::string, Json> json_payloads;
    std::size_t sink_calls{0};
    std::size_t side_effect_calls{0};
    std::vector<Json> progress;
    std::vector<Json> variable_outputs;
    Json persisted_variable_outputs;
};

Observation run(const Workflow &definition, const std::string &filename,
                const std::string &fail_path = {}, std::size_t cancel_after = 0,
                const Json &item_schema = {{"type", "string"}}) {
    const auto operations = registry(item_schema);
    const auto path = test::tmp_projects_dir() / filename;
    std::error_code file_error;
    std::filesystem::remove(path, file_error);
    auto project = Project::create({path, Json::object()});
    project.set_workflow(definition, operations);
    WorkflowExecutionManager execution(project);
    execution.create();
    execution.transition(ExecutionState::running);
    Observation observation;
    project.set_workflow_result_payload_resolver([&observation](const Json &reference) {
        const auto result_id = reference.value("result_id", std::string{});
        const auto payload = observation.json_payloads.find(result_id);
        if (payload == observation.json_payloads.end())
            throw std::runtime_error("test JSON payload is unavailable for result " + result_id);
        return payload->second;
    });
    project.set_operation_event_callback([&observation](std::string_view, std::string_view event,
                                                        const Json &payload) {
        if (event == "workflow.iteration.progress") observation.progress.push_back(payload);
        if (event == "operation.completed" && payload.contains("output_result_ids"))
            observation.variable_outputs.push_back(payload);
    });
    try {
        observation.result = project.run_operation_graph(operations,
            [&observation, &execution, &fail_path, cancel_after](
                const std::string &operation, const Json &parameters, const std::string &instance,
                const Json &inputs, const std::string &, bool) {
                if (operation == "test.loop_items") {
                    return Json{{"status", "completed"}, {"emitted_results", {{"items", {
                        {"result_id", "loop-items-" + instance}, {"representation", "json"},
                        {"payload", parameters.at("values")}}}}}};
                }
                if (operation == "test.loop_capture") {
                    const auto result_id = "loop-capture-" + instance;
                    observation.json_payloads[result_id] = parameters.at("value");
                    return Json{{"status", "completed"}, {"emitted_results", {{"capture", {
                        {"result_id", result_id}, {"representation", "json"},
                        {"payload", parameters.at("value")}}}}}};
                }
                if (operation == "test.loop_table_seed" || operation == "test.create_table")
                    return Json{{"status", "completed"}, {"emitted_results", {{"table", {
                        {"result_id", "initial-table"}, {"representation", "table"}}}}}};
                if (operation == "test.loop_table") {
                    const auto &item = parameters.at("item");
                    const auto path_value = item.is_string()
                        ? item.get<std::string>() : item.value("path", std::string{});
                    const auto scope_path = inputs.value("$streamfind_scope_path", std::string{});
                    const auto iteration = inputs.value("$streamfind_iteration", Json::object());
                    observation.paths.push_back(path_value);
                    observation.captures.push_back(parameters.at("capture").get<std::string>());
                    if (inputs.contains("state"))
                        observation.table_states.push_back(
                            inputs.at("state").value("result_id", std::string{}));
                    observation.indices.push_back(iteration.at("index").get<std::size_t>());
                    observation.keys.push_back(iteration.at("key").get<std::string>());
                    observation.scopes.push_back(scope_path);
                    if (cancel_after != 0 && observation.paths.size() == cancel_after)
                        static_cast<void>(execution.cancel());
                    if (path_value == fail_path)
                        throw std::runtime_error("injected iteration read failure");
                    const auto echo_result_id = "echo-result-" + std::to_string(observation.paths.size());
                    const auto echo_payload = path_value + "|" + parameters.at("capture").get<std::string>();
                    observation.json_payloads[echo_result_id] = echo_payload;
                    return Json{{"status", "completed"}, {"emitted_results", {
                        {"table", {{"result_id", "table-result-" + std::to_string(observation.paths.size())},
                                    {"representation", "table"}}},
                        {"echo", {{"result_id", echo_result_id},
                                   {"representation", "json"},
                                   {"payload", echo_payload}}}}}};
                }
                if (operation == "test.loop_sink") {
                    ++observation.sink_calls;
                    require(inputs.contains("table") && inputs.at("table").is_object() &&
                                inputs.at("table").value("result_id", std::string{}) == "table-result-2" &&
                                inputs.at("table").value("pref_label", std::string{}) == "Configured table label" &&
                                inputs.at("table").value("definition", std::string{}) ==
                                    "The table produced for the current item.",
                            "For each did not return the final table with its source output context: " +
                                inputs.at("table").dump());
                    const auto value = inputs.value("value", Json::object());
                    const auto expected = observation.paths.at(1) + "|sample-set";
                    require(value.is_object() &&
                                value.value("pref_label", std::string{}) == "Configured value label" &&
                                value.value("definition", std::string{}) == "The value produced for the current item." &&
                                (
                                 value.value("result_id", std::string{}) == "echo-result-2" &&
                                 (!value.contains("payload") || value.at("payload") == expected)),
                            "For each did not preserve the final scalar source output context downstream: " +
                                value.dump());
                    return Json{{"status", "completed"}, {"emitted_results", Json::object()}};
                }
                if (operation == "test.loop_side_effect") {
                    ++observation.side_effect_calls;
                    return Json{{"status", "completed"}, {"emitted_results", Json::object()}};
                }
                throw std::runtime_error("unexpected bounded loop operation: " + operation);
            });
    } catch (const Error &error) {
        observation.failure = error.what();
        observation.failure_code = error.code();
        if (error.code() == ErrorCode::Cancelled &&
            execution.current().value("status", std::string{}) == "cancelling")
            execution.transition(ExecutionState::cancelled);
    } catch (const std::exception &error) {
        observation.failure = error.what();
    }
    observation.persisted_variable_outputs = project.get_workflow_variable_outputs();
    project.close();
    return observation;
}

} // namespace streamfind::workflow_bounded_iteration_contract_detail

int main() {
    using namespace streamfind;
    using namespace streamfind::workflow_bounded_iteration_contract_detail;
    std::string stage = "initialize";
    try {
        const auto root = std::filesystem::absolute(test::tmp_projects_dir()).generic_string();
        const auto second_path = (test::tmp_projects_dir() / "trace-second.csv").generic_string();
        const auto first_path = (test::tmp_projects_dir() / "trace-first.csv").generic_string();
        const Json items = Json::array({second_path, first_path});
        const auto operations = registry();
        auto definition = workflow(items);
        stage = "validate scalar loop";
        definition.validate(operations);
        stage = "export and reopen scalar loop";
        const auto exported = definition.to_json();
        const auto reopened = Workflow::from_json(exported);
        require(reopened.to_json() == exported,
                "bounded loop contract changed across workflow export and reopen");
        stage = "expand scalar loop";
        const auto expanded = reopened.expand_subgraphs(&operations);
        require(expanded.operations.size() == 4 && expanded.connections.size() == 4 &&
                    expanded.for_each_runtime.size() == 1 &&
                    expanded.for_each_runtime.front().operations.size() == 2,
                "bounded loop did not normalize to one structural call and an isolated body template");
        require(expanded.for_each_runtime.front().outputs.at("table").at("schema") == Json{{"type", "table"}} &&
                    expanded.for_each_runtime.front().outputs.at("echo").at("schema") == Json{{"type", "string"}} &&
                    !expanded.for_each_runtime.front().outputs.at("table").contains("state_input") &&
                    !expanded.for_each_runtime.front().outputs.at("echo").contains("state_input"),
                "For each output schemas changed or retained removed carried-state metadata");

        stage = "execute reusable function inside a loop";
        auto nested_json = reopened.to_json();
        auto &loop_body = nested_json["subgraphs"][0];
        auto function_operation = loop_body["operations"][0];
        Json function_inputs = loop_body["inputs"];
        for (auto &input : function_inputs)
            for (auto &target : input["targets"]) target["operation_id"] = 10;
        Json function_outputs = loop_body["outputs"];
        loop_body["inputs"] = Json::array();
        for (auto &input : function_inputs) {
            const auto id = input.at("id").get<std::string>();
            loop_body["inputs"].push_back({{"id", id}, {"schema", input.at("schema")},
                {"targets", Json::array({{{"operation_id", 11}, {"target_port", "input:" + id}}})}});
        }
        for (auto &output : loop_body["outputs"]) {
            output["source_operation"] = 11;
            output["source_port"] = "output:" + output.at("id").get<std::string>();
        }
        loop_body["operations"].erase(loop_body["operations"].begin());
        loop_body["subgraph_calls"] = Json::array({{{"id", 11}, {"subgraph_id", "table_function"}, {"version", 1}}});
        nested_json["subgraphs"].push_back({{"id", "table_function"}, {"version", 1},
            {"inputs", function_inputs}, {"outputs", function_outputs},
            {"operations", Json::array({function_operation})}, {"connections", Json::array()}});
        // Wrap the function in another function and order the side effect after it.
        Json wrapper_inputs = nested_json["subgraphs"][0]["inputs"];
        Json wrapper_outputs = nested_json["subgraphs"][0]["outputs"];
        nested_json["subgraphs"].push_back({{"id", "table_wrapper"}, {"version", 1},
            {"inputs", wrapper_inputs}, {"outputs", wrapper_outputs},
            {"operations", Json::array()}, {"connections", Json::array()},
            {"subgraph_calls", Json::array({{{"id", 11}, {"subgraph_id", "table_function"}, {"version", 1}}})}});
        nested_json["subgraphs"][0]["subgraph_calls"][0]["subgraph_id"] = "table_wrapper";
        nested_json["subgraphs"][0]["control_connections"] = Json::array({{{"source_operation", 11}, {"source_port", "next"},
            {"target_operation", 40}, {"target_port", "execution"}}});
        const auto nested_run = run(Workflow::from_json(nested_json), "streamfind-workflow-loop-function.duckdb");
        require(nested_run.failure.empty() && nested_run.paths == std::vector<std::string>{second_path, first_path} &&
                    nested_run.side_effect_calls == 2,
                "reusable function inside loop failed: " + nested_run.failure);

        stage = "execute scalar loop";
        const auto success = run(reopened, "streamfind-workflow-loop-success.duckdb");
        require(success.failure.empty(), "for_each execution failed: " + success.failure);
        require(success.result.value("status", std::string{}) == "completed",
                "for_each did not complete successfully: " + success.result.dump());
        require(success.paths == std::vector<std::string>{second_path, first_path},
                "for_each changed item order: " + Json(success.paths).dump());
        require(success.indices == std::vector<std::size_t>{0, 1},
                "for_each produced incorrect indices: " + Json(success.indices).dump());
        require(success.keys == std::vector<std::string>{second_path, first_path},
                "for_each produced incorrect keys: " + Json(success.keys).dump());
        require(success.captures == std::vector<std::string>{"sample-set", "sample-set"},
                "For each did not use the captured value consistently in each iteration");
        require(success.scopes.size() == 2 && success.scopes[0] != success.scopes[1] &&
                    success.scopes[0].find("iteration:0") != std::string::npos &&
                    success.scopes[1].find("iteration:1") != std::string::npos &&
                    success.scopes[0].find(fingerprint::hash(second_path)) != std::string::npos &&
                    success.sink_calls == 1 &&
                    success.side_effect_calls == 2 &&
                    success.progress.size() == 2,
                "loop child scopes, per-iteration effects, progress, or last-iteration output forwarding failed");

        stage = "reject loop-specific feedback";
        auto invalid_feedback = workflow(items).to_json();
        invalid_feedback["for_each_calls"][0]["feedback"] = Json::array({{{"output", "table"}, {"input", "state"}}});
        bool invalid_feedback_rejected = false;
        try { Workflow::from_json(invalid_feedback).validate(operations); }
        catch (const Error &) { invalid_feedback_rejected = true; }
        require(invalid_feedback_rejected, "For each accepted feedback into the iteration item");

        stage = "execute workflow variables across iterations";
        auto variable_json = workflow(items).to_json();
        variable_json["operations"].push_back({{"id", 6}, {"operation", "test.create_table"},
                                               {"parameters", {{"name", "accumulator"}}}});
        variable_json["control_connections"] = Json::array({{{"source_operation", 6},
            {"source_port", "next"}, {"target_operation", 2}, {"target_port", "execution"}}});
        auto &body = variable_json["subgraphs"][0];
        body["operations"].push_back({{"id", 20}, {"operation", "test.get_table"},
                                       {"parameters", {{"name", "accumulator"}}}});
        body["operations"].push_back({{"id", 21}, {"operation", "test.set_table"},
                                       {"parameters", {{"name", "accumulator"}}}});
        body["connections"].push_back({{"source_operation", 20}, {"source_port", "table"},
            {"target_operation", 10}, {"target_port", "state"}});
        body["connections"].push_back({{"source_operation", 10}, {"source_port", "table"},
            {"target_operation", 21}, {"target_port", "table"}});
        body["control_connections"] = Json::array({{{"source_operation", 21},
            {"source_port", "next"}, {"target_operation", 40}, {"target_port", "execution"}}});
        auto duplicate_variables = variable_json;
        duplicate_variables["operations"].push_back({{"id", 7}, {"operation", "test.create_table"},
                                                    {"parameters", {{"name", "accumulator"}}}});
        bool duplicate_rejected = false;
        try { Workflow::from_json(duplicate_variables).validate(operations); }
        catch (const Error &) { duplicate_rejected = true; }
        require(duplicate_rejected, "Duplicate variable declarations were accepted");
        auto variable_workflow = Workflow::from_json(variable_json);
        variable_workflow.validate(operations);
        const auto variable_run = run(variable_workflow, "streamfind-workflow-variable.duckdb");
        require(variable_run.failure.empty() &&
                    variable_run.table_states == std::vector<std::string>{"initial-table", "table-result-1"},
                "Workflow variables did not retain result references across iterations: " + variable_run.failure);
        const auto has_variable_output = [&](const std::string &local_id, const std::string &result_id) {
            return std::any_of(variable_run.variable_outputs.begin(), variable_run.variable_outputs.end(),
                [&](const Json &event) {
                    return event.value("local_node_id", std::string{}) == local_id &&
                        event.value("loop_node_id", std::string{}) == "2" &&
                        event.at("output_result_ids").value("table", std::string{}) == result_id;
                });
        };
        require(has_variable_output("20", "initial-table") && has_variable_output("20", "table-result-1") &&
                    has_variable_output("21", "table-result-2") &&
                    has_variable_output("10", "table-result-1") &&
                    has_variable_output("10", "table-result-2") &&
                    std::any_of(variable_run.variable_outputs.begin(), variable_run.variable_outputs.end(),
                        [](const Json &event) {
                            return !event.contains("loop_node_id") &&
                                event.at("output_result_ids").value("table", std::string{}) == "initial-table";
                        }),
                "Variable output events did not identify their referenced results");
        require(variable_run.persisted_variable_outputs.is_array() &&
                    std::any_of(variable_run.persisted_variable_outputs.begin(), variable_run.persisted_variable_outputs.end(),
                        [](const Json &binding) {
                            return binding.value("node_id", std::string{}) == "20" &&
                                binding.value("scope_path", std::string{}).find("/iteration:1/") != std::string::npos &&
                                binding.at("output_result_ids").value("table", std::string{}) == "table-result-1";
                        }), "Variable references were not persisted with their iteration scope");

        stage = "execute repeated items with positional ID array";
        const Json repeated_items = Json::array({second_path, second_path});
        const Json repeated_ids = Json::array({"series-repeat-1", "series-repeat-2"});
        const auto repeated = run(workflow(repeated_items, 4, 32, {}, {{"type", "string"}},
            true, repeated_ids),
            "streamfind-workflow-loop-companion-ids.duckdb");
        require(repeated.failure.empty() &&
                    repeated.paths == std::vector<std::string>{second_path, second_path} &&
                    repeated.keys == std::vector<std::string>{"series-repeat-1", "series-repeat-2"} &&
                    repeated.captures == std::vector<std::string>{"sample-set", "sample-set"} &&
                    repeated.indices == std::vector<std::size_t>{0, 1} &&
                    repeated.side_effect_calls == 2,
                "positional companion IDs did not preserve repeated paths, identity, provenance, or effects");

        const Json manifest_schema{{"type", "object"}, {"properties", {
            {"path", {{"type", "string"}}}, {"series_id", {{"type", "string"}}}}}};
        const Json manifest = Json::array({
            {{"path", second_path}, {"series_id", "series-b"}},
            {{"path", first_path}, {"series_id", "series-a"}}});
        stage = "execute keyed manifest loop";
        const auto keyed_manifest = run(workflow(manifest, 4, 32, "series_id", manifest_schema),
            "streamfind-workflow-loop-keyed-manifest.duckdb", {}, 0, manifest_schema);
        require(keyed_manifest.failure.empty() &&
                    keyed_manifest.paths == std::vector<std::string>{second_path, first_path} &&
                    keyed_manifest.keys == std::vector<std::string>{"series-b", "series-a"} &&
                    keyed_manifest.captures == std::vector<std::string>{"sample-set", "sample-set"},
                "keyed manifest iteration did not preserve stable keys or captured values");

        const auto item_only = run(workflow(items, 4, 32, {}, {{"type", "string"}}, false),
            "streamfind-workflow-loop-item-only.duckdb");
        require(item_only.failure.empty() && item_only.paths == std::vector<std::string>{second_path, first_path} &&
                    item_only.keys == std::vector<std::string>{second_path, first_path},
                "for_each body incorrectly required its optional index and key inputs to be mapped");

        const auto limited = run(workflow(Json::array({second_path, first_path, second_path}), 2),
                                 "streamfind-workflow-loop-limit.duckdb");
        require(limited.failure.find("exceeding max_iterations=2") != std::string::npos &&
                    limited.paths.empty() && limited.sink_calls == 0,
                "for_each dispatched work beyond its maximum iteration count");

        const auto work_limited = run(workflow(items, 4, 3),
                                      "streamfind-workflow-loop-work-limit.duckdb");
        require(work_limited.failure.find("exceeds max_work_items=3") != std::string::npos &&
                    work_limited.paths.empty() && work_limited.sink_calls == 0,
                "for_each dispatched work beyond its total work budget");

        const auto empty = run(workflow(Json::array()), "streamfind-workflow-loop-empty.duckdb");
        require(empty.failure.find("received no items") != std::string::npos && empty.paths.empty() &&
                    empty.sink_calls == 0,
                "empty input did not follow its declared fail policy");

        auto no_output_json = definition.to_json();
        no_output_json["subgraphs"][0]["outputs"] = Json::array();
        auto &no_output_connections = no_output_json["connections"];
        no_output_connections.erase(std::remove_if(no_output_connections.begin(), no_output_connections.end(),
            [](const Json &connection) {
                return connection.value("source_operation", 0) == 2;
            }), no_output_connections.end());
        auto &no_output_operations = no_output_json["operations"];
        no_output_operations.erase(std::remove_if(no_output_operations.begin(), no_output_operations.end(),
            [](const Json &operation) { return operation.value("id", 0) == 3; }),
            no_output_operations.end());
        auto no_output_workflow = Workflow::from_json(no_output_json);
        no_output_workflow.validate(operations);
        const auto no_output_expansion = no_output_workflow.expand_subgraphs(&operations);
        require(no_output_expansion.for_each_runtime.size() == 1 &&
                    no_output_expansion.for_each_runtime.front().outputs.empty(),
                "new For each workflow did not preserve an empty output boundary");
        const auto no_outputs = run(no_output_workflow, "streamfind-workflow-loop-no-outputs.duckdb");
        require(no_outputs.failure.empty() && no_outputs.paths == std::vector<std::string>{second_path, first_path} &&
                    no_outputs.sink_calls == 0,
                "For each without exposed outputs could not execute its body");

        const auto duplicate_keys = run(workflow(Json::array({second_path, second_path})),
            "streamfind-workflow-loop-duplicate-key.duckdb");
        require(duplicate_keys.failure.find("non-empty and unique") != std::string::npos &&
                    duplicate_keys.paths.empty() && duplicate_keys.sink_calls == 0,
                "duplicate path keys were not rejected before dispatch");

        const Json duplicate_manifest = Json::array({
            {{"path", second_path}, {"series_id", "series-a"}},
            {{"path", first_path}, {"series_id", "series-a"}}});
        const auto duplicate_manifest_keys = run(
            workflow(duplicate_manifest, 4, 32, "series_id", manifest_schema),
            "streamfind-workflow-loop-duplicate-manifest-key.duckdb", {}, 0, manifest_schema);
        require(duplicate_manifest_keys.failure.find("non-empty and unique") != std::string::npos &&
                    duplicate_manifest_keys.paths.empty() && duplicate_manifest_keys.sink_calls == 0,
                "duplicate keyed manifest IDs were not rejected before dispatch");

        const auto failed_iteration = run(reopened, "streamfind-workflow-loop-failure.duckdb", first_path);
        require(failed_iteration.failure.find("injected iteration read failure") != std::string::npos &&
                    failed_iteration.paths == std::vector<std::string>{second_path, first_path} &&
                    failed_iteration.sink_calls == 0,
                "failed iteration published a partial aggregate table");

        const auto cancelled = run(reopened, "streamfind-workflow-loop-cancel.duckdb", {}, 1);
        require(cancelled.failure_code == ErrorCode::Cancelled &&
                    cancelled.paths == std::vector<std::string>{second_path} &&
                    cancelled.sink_calls == 0,
                "cancellation did not stop the next iteration and suppress collection");

        auto invalid = reopened;
        invalid.for_each_calls[0]["max_iterations"] = 0;
        bool invalid_limit_rejected = false;
        try { invalid.validate(operations); }
        catch (const Error &) { invalid_limit_rejected = true; }
        require(invalid_limit_rejected,
                "bounded loop with a non-positive maximum was accepted");

        auto invalid_keys = workflow(items, 4, 32, {}, {{"type", "string"}}, true,
            Json::array({"same", "same"}));
        bool duplicate_companion_ids_rejected = false;
        try { invalid_keys.validate(operations); }
        catch (const Error &) { duplicate_companion_ids_rejected = true; }
        require(duplicate_companion_ids_rejected,
                "duplicate positional companion IDs were accepted");

        const auto mismatched_companion_ids = run(workflow(items, 4, 32, {},
            {{"type", "string"}}, true, Json::array({"series-only"})),
            "streamfind-workflow-loop-companion-id-count.duckdb");
        require(mismatched_companion_ids.failure.find("key_values count must match items count") !=
                    std::string::npos && mismatched_companion_ids.paths.empty() &&
                    mismatched_companion_ids.sink_calls == 0,
                "mismatched positional companion ID count was not rejected before dispatch");

        std::cout << "workflow bounded iteration contract passed from " << root << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << stage << ": " << error.what() << '\n';
        return 1;
    }
}
