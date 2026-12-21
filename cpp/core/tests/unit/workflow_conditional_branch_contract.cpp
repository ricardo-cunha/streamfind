#include "streamfind/project.hpp"
#include "../support/tmp_projects.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace streamfind::workflow_conditional_branch_contract_detail {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

ParameterDefinition boolean_parameter(const std::string &name) {
    return {name, "Boolean value", {ParameterType::boolean}, nullptr, true, true,
            Json::object(), ""};
}

OperationDefinition boolean_source() {
    OperationDefinition definition;
    definition.id = "test.branch_condition";
    definition.name = definition.id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.parameters.definitions.push_back(boolean_parameter("take_true"));
    definition.output_ports.push_back({"condition", "test.boolean", "one", {"json"}, false,
                                       {{"type", "boolean"}}});
    return definition;
}

OperationDefinition branch_action(const std::string &id, const std::string &parameter) {
    OperationDefinition definition;
    definition.id = id;
    definition.name = id;
    definition.plugin = "test";
    definition.cacheable = false;
    definition.execution_inputs.push_back({"execution", "execution_flow", "one", {}, true, {{"type", "execution"}}});
    definition.execution_outputs.push_back({"next", "execution_flow", "one", {}, true, {{"type", "execution"}}});
    definition.parameters.definitions.push_back({parameter, "Branch label", {ParameterType::string},
        nullptr, true, "", Json::object(), ""});
    return definition;
}

Workflow workflow(bool take_true) {
    return Workflow::from_json({
        {"metadata", {{"name", "Conditional execution pins"},
                       {"description", "Route actions through main-canvas execution wires."},
                       {"schema_version", 3}, {"workflow_id", "conditional-execution-pins"},
                       {"version", 1}, {"definition_revision", 1}}},
        {"operations", Json::array({
            Json{{"id", 1}, {"operation", "test.branch_condition"},
                 {"parameters", {{"take_true", take_true}}}},
            Json{{"id", 3}, {"operation", "test.branch_write"},
                 {"parameters", {{"arm", "true"}}}},
            Json{{"id", 4}, {"operation", "test.branch_finish"},
                 {"parameters", {{"arm", "true"}}}},
            Json{{"id", 5}, {"operation", "test.branch_write"},
                 {"parameters", {{"arm", "false"}}}},
            Json{{"id", 6}, {"operation", "test.branch_finish"},
                 {"parameters", {{"arm", "false"}}}}})},
        {"connections", Json::array()},
        {"conditional_calls", Json::array({
            Json{{"id", 2}, {"condition", {{"source_operation", 1}, {"source_port", "condition"}}}}})},
        {"control_connections", Json::array({
            Json{{"source_operation", 2}, {"source_port", "true"},
                 {"target_operation", 3}, {"target_port", "execution"}},
            Json{{"source_operation", 2}, {"source_port", "false"},
                 {"target_operation", 5}, {"target_port", "execution"}},
            Json{{"source_operation", 3}, {"source_port", "next"},
                 {"target_operation", 4}, {"target_port", "execution"}},
            Json{{"source_operation", 5}, {"source_port", "next"},
                 {"target_operation", 6}, {"target_port", "execution"}}})}});
}

OperationRegistry registry() {
    OperationRegistry operations;
    operations.register_operation(Operation(boolean_source()));
    operations.register_operation(Operation(branch_action("test.branch_write", "arm")));
    operations.register_operation(Operation(branch_action("test.branch_finish", "arm")));
    return operations;
}

struct RunObservation {
    Json result;
    std::vector<std::string> actions;
    std::string failure;
};

RunObservation run(const Workflow &definition, const std::string &filename,
                   const std::string &failing_arm = {}) {
    const auto operations = registry();
    const auto path = test::tmp_projects_dir() / filename;
    std::error_code error;
    std::filesystem::remove(path, error);
    auto project = Project::create({path, Json::object()});
    project.set_workflow(definition, operations);
    RunObservation observation;
    try {
        observation.result = project.run_operation_graph(operations,
            [&observation, &failing_arm](const std::string &operation, const Json &parameters,
                const std::string &instance, const Json &, const std::string &, bool) {
                Json emitted = Json::object();
                if (operation == "test.branch_condition") {
                    emitted["condition"] = {{"result_id", "condition-" + instance},
                        {"representation", "json"}, {"payload", parameters.at("take_true")}};
                } else if (operation == "test.branch_write" || operation == "test.branch_finish") {
                    const auto arm = parameters.at("arm").get<std::string>();
                    observation.actions.push_back(operation + ":" + arm);
                    if (operation + ":" + arm == failing_arm)
                        throw std::runtime_error("injected selected branch action failure");
                }
                return Json{{"status", "completed"}, {"emitted_results", std::move(emitted)}};
            });
    } catch (const std::exception &exception) {
        observation.failure = exception.what();
    }
    project.close();
    return observation;
}

} // namespace streamfind::workflow_conditional_branch_contract_detail

int main() {
    using namespace streamfind;
    using namespace streamfind::workflow_conditional_branch_contract_detail;
    try {
        const auto operations = registry();
        const auto definition = workflow(false);
        definition.validate(operations);
        const auto exported = definition.to_json();
        const auto reopened = Workflow::from_json(exported);
        require(reopened.to_json() == exported,
                "execution control wires changed across workflow export and reopen");
        const auto expanded = reopened.expand_subgraphs(&operations);
        require(expanded.operations.size() == 6 && expanded.control_connections.size() == 4 &&
                    expanded.execution_dependencies.size() == 5 &&
                    expanded.conditional_runtime.size() == 1,
                "If and operation execution pins did not normalize to ordered control dependencies");
        require(expanded.operations.end() != std::find_if(expanded.operations.begin(), expanded.operations.end(),
                    [](const WorkflowOperation &operation) {
                        return operation.id == "2" && operation.operation == "streamfind.controls.if";
                    }),
                "If did not become an executable control step in the normalized graph");

        const auto false_run = run(reopened, "streamfind-workflow-control-false.duckdb");
        require(false_run.failure.empty() && false_run.result.value("status", std::string{}) == "completed" &&
                    false_run.actions == std::vector<std::string>{
                        "test.branch_write:false", "test.branch_finish:false"},
                "False execution route did not run only its explicitly chained operations");
        std::size_t skipped_false = 0;
        for (const auto &step : false_run.result.at("operations"))
            if (step.value("status", std::string{}) == "skipped") {
                ++skipped_false;
                require(step.value("skip_reason", std::string{}) == "execution_input_not_active",
                        "inactive execution path has an unexpected skip reason");
            }
        require(skipped_false == 2,
                "False selection did not skip both operations on the True route");

        const auto true_run = run(workflow(true), "streamfind-workflow-control-true.duckdb");
        require(true_run.failure.empty() && true_run.result.value("status", std::string{}) == "completed" &&
                    true_run.actions == std::vector<std::string>{
                        "test.branch_write:true", "test.branch_finish:true"},
                "True execution route did not run only its explicitly chained operations");

        const auto inactive_failure = run(workflow(false),
            "streamfind-workflow-control-inactive-failure.duckdb", "test.branch_write:true");
        require(inactive_failure.failure.empty() && inactive_failure.actions ==
                    std::vector<std::string>{"test.branch_write:false", "test.branch_finish:false"},
                "An action on the inactive branch was dispatched");
        const auto active_failure = run(workflow(true),
            "streamfind-workflow-control-active-failure.duckdb", "test.branch_write:true");
        require(active_failure.failure.find("injected selected branch action failure") != std::string::npos &&
                    active_failure.actions == std::vector<std::string>{"test.branch_write:true"},
                "Failure from an active branch action did not stop the workflow chain");

        auto function_graph = workflow(true).to_json();
        auto &nodes = function_graph["operations"];
        Json action = nodes.at(1);
        action["id"] = 10;
        nodes.erase(nodes.begin() + 1);
        function_graph["subgraphs"] = Json::array({{{"id", "write_function"}, {"version", 1},
            {"inputs", Json::array()}, {"outputs", Json::array()},
            {"operations", Json::array({action})}, {"connections", Json::array()}}});
        function_graph["subgraph_calls"] = Json::array({{{"id", 3}, {"subgraph_id", "write_function"}, {"version", 1}}});
        const auto function_true = run(Workflow::from_json(function_graph), "streamfind-function-true.duckdb");
        require(function_true.failure.empty() && function_true.actions ==
                    std::vector<std::string>{"test.branch_write:true", "test.branch_finish:true"},
                "Selected function failed to execute and continue: " + function_true.failure);
        function_graph["conditional_calls"][0]["condition"]["source_operation"] = 1;
        function_graph["operations"][0]["parameters"]["take_true"] = false;
        const auto function_false = run(Workflow::from_json(function_graph), "streamfind-function-false.duckdb");
        require(function_false.failure.empty() && function_false.actions ==
                    std::vector<std::string>{"test.branch_write:false", "test.branch_finish:false"},
                "Unselected function body or continuation executed: " + function_false.failure);
        const auto function_failure = run(Workflow::from_json(function_graph),
            "streamfind-function-failure.duckdb", "test.branch_write:false");
        require(function_failure.failure.find("injected selected branch action failure") != std::string::npos &&
                    function_failure.actions == std::vector<std::string>{"test.branch_write:false"},
                "Function failure did not stop continuation");

        auto invalid = reopened;
        invalid.conditional_calls[0]["condition"]["source_port"] = "missing";
        bool invalid_condition_rejected = false;
        try { invalid.validate(operations); }
        catch (const Error &) { invalid_condition_rejected = true; }
        require(invalid_condition_rejected, "If with an unknown condition output was accepted");

        invalid = reopened;
        invalid.control_connections[0]["source_port"] = "next";
        bool invalid_if_pin_rejected = false;
        try { invalid.validate(operations); }
        catch (const Error &) { invalid_if_pin_rejected = true; }
        require(invalid_if_pin_rejected, "If accepted an undeclared execution output pin");

        invalid = reopened;
        invalid.control_connections.push_back({{"source_operation", 1}, {"source_port", "next"},
            {"target_operation", 3}, {"target_port", "execution"}});
        bool duplicate_execution_input_rejected = false;
        try { invalid.validate(operations); }
        catch (const Error &) { duplicate_execution_input_rejected = true; }
        require(duplicate_execution_input_rejected,
                "An operation execution input accepted multiple incoming control wires");

        std::cout << "workflow conditional execution pin contract passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
