#include "streamfind/project.hpp"
#include "../support/tmp_projects.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace streamfind::workflow_subgraph_contract_detail {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

OperationDefinition boolean_operation(const std::string &id, bool source, bool sink) {
    OperationDefinition definition;
    definition.id = id;
    definition.name = id;
    definition.plugin = "test";
    definition.cacheable = false;
    if (!source)
        definition.parameters.definitions.push_back({"input", "Boolean input",
            {ParameterType::boolean}, nullptr, true, nullptr, Json::object(), "test.boolean"});
    if (!sink)
        definition.output_ports.push_back({"value", "test.boolean", "one", {"json"}, false,
                                           {{"type", "boolean"}}});
    return definition;
}

Workflow test_workflow() {
    return Workflow::from_json({
        {"metadata", {{"name", "Reusable boolean body"},
                       {"description", "Invert a value through a typed reusable subgraph."},
                       {"schema_version", 3}, {"workflow_id", "subgraph-contract"},
                       {"version", 1}, {"definition_revision", 1}}},
        {"operations", Json::array({
            {{"id", 1}, {"operation", "test.boolean_source"}, {"parameters", Json::object()}},
            {{"id", 3}, {"operation", "test.boolean_sink"}, {"parameters", Json::object()}},
            {{"id", 5}, {"operation", "test.boolean_sink"}, {"parameters", Json::object()}}})},
        {"connections", Json::array({
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 2}, {"target_port", "input:value"}},
            {{"source_operation", 2}, {"source_port", "output:value"},
             {"target_operation", 3}, {"target_port", "parameter:input"}},
            {{"source_operation", 1}, {"source_port", "value"},
             {"target_operation", 4}, {"target_port", "input:value"}},
            {{"source_operation", 4}, {"source_port", "output:value"},
             {"target_operation", 5}, {"target_port", "parameter:input"}}})},
        {"subgraphs", Json::array({
            {{"id", "boolean_invert"}, {"version", 1},
             {"input_node_position", {{"x", 64}, {"y", 176}}},
             {"output_node_position", {{"x", 1088}, {"y", 192}}},
             {"inputs", Json::array({
                 {{"id", "value"}, {"schema", {{"type", "boolean"}}},
                  {"targets", Json::array({
                      {{"operation_id", 10}, {"target_port", "parameter:input"}}})}}})},
             {"outputs", Json::array({
                 {{"id", "value"}, {"schema", {{"type", "boolean"}}},
                  {"source_operation", 10}, {"source_port", "value"}}})},
             {"operations", Json::array({
                 {{"id", 10}, {"operation", "test.boolean_invert"},
                  {"parameters", Json::object()}}})},
             {"connections", Json::array()}}})},
        {"subgraph_calls", Json::array({
            {{"id", 2}, {"subgraph_id", "boolean_invert"}, {"version", 1}},
            {{"id", 4}, {"subgraph_id", "boolean_invert"}, {"version", 1}}})}});
}

OperationRegistry test_registry() {
    OperationRegistry registry;
    registry.register_operation(Operation(boolean_operation("test.boolean_source", true, false)));
    registry.register_operation(Operation(boolean_operation("test.boolean_invert", false, false)));
    registry.register_operation(Operation(boolean_operation("test.boolean_sink", false, true)));
    return registry;
}

} // namespace streamfind::workflow_subgraph_contract_detail

int main() {
    using namespace streamfind;
    using namespace streamfind::workflow_subgraph_contract_detail;
    try {
        auto registry = test_registry();
        auto workflow = test_workflow();
        workflow.validate(registry);

        const auto exported = workflow.to_json();
        require(exported.at("subgraphs").at(0).at("input_node_position") ==
                    Json{{"x", 64}, {"y", 176}} &&
                exported.at("subgraphs").at(0).at("output_node_position") ==
                    Json{{"x", 1088}, {"y", 192}},
                "subgraph boundary node positions were not serialized");
        const auto reopened = Workflow::from_json(exported);
        require(reopened.to_json() == exported,
                "subgraph definitions and calls changed across workflow export/reopen");
        reopened.validate(registry);

        const auto expanded = reopened.expand_subgraphs(&registry);
        require(expanded.operations.size() == 9 && expanded.connections.size() == 4,
                "two reusable calls did not normalize to the expected typed DAG");
        std::vector<std::string> scope_paths;
        std::vector<std::string> scoped_ids;
        for (const auto &operation : expanded.operations)
            if (!operation.scope_path.empty() && !operation.control.contains("function_boundary")) {
                scope_paths.push_back(operation.scope_path);
                scoped_ids.push_back(operation.id);
                require(operation.node_number == (operation.scope_path.starts_with("call:2/") ? "2.1" : "4.1"),
                        "subgraph result numbering did not follow its caller and local node");
            }
        std::sort(scope_paths.begin(), scope_paths.end());
        std::sort(scoped_ids.begin(), scoped_ids.end());
        require(scope_paths == std::vector<std::string>({
                    "call:2/subgraph:boolean_invert@1/node:10",
                    "call:4/subgraph:boolean_invert@1/node:10"}) &&
                scoped_ids.size() == 2 && scoped_ids[0] != scoped_ids[1],
                "reusable calls do not have isolated scoped paths and instance ids");
        const auto expanded_again = reopened.expand_subgraphs(&registry);
        const auto scoped_again = std::find_if(expanded_again.operations.begin(), expanded_again.operations.end(),
            [](const WorkflowOperation &operation) {
                return operation.scope_path == "call:2/subgraph:boolean_invert@1/node:10";
            });
        require(scoped_again != expanded_again.operations.end() && scoped_again->id ==
                    std::find_if(expanded.operations.begin(), expanded.operations.end(),
                        [](const WorkflowOperation &operation) {
                            return operation.scope_path == "call:2/subgraph:boolean_invert@1/node:10";
                        })->id,
                "expanded scoped node id is not stable across repeated normalization");

        const auto project_path = test::tmp_projects_dir() / "streamfind-workflow-subgraph-contract.duckdb";
        std::error_code error;
        std::filesystem::remove(project_path, error);
        auto project = Project::create({project_path, Json::object()});
        project.set_workflow(reopened, registry);
        std::vector<std::string> invoked_scopes;
        const auto result = project.run_operation_graph(registry,
            [&invoked_scopes](const std::string &operation, const Json &parameters, const std::string &instance,
               const Json &inputs, const std::string &, bool) {
                Json value = true;
                if (operation == "test.boolean_invert") {
                    require(instance != "1" && instance != "3",
                            "nested operation reused a caller node id");
                    const auto scope_path = inputs.value("$streamfind_scope_path", std::string{});
                    require(scope_path == "call:2/subgraph:boolean_invert@1/node:10" ||
                                scope_path == "call:4/subgraph:boolean_invert@1/node:10",
                            "runner did not receive the subgraph scope path");
                    invoked_scopes.push_back(scope_path);
                    value = !parameters.at("input").get<bool>();
                } else if (operation == "test.boolean_sink") {
                    value = parameters.at("input").get<bool>();
                    require(!value, "subgraph output did not reach the caller's sink");
                }
                Json emitted = Json::object();
                if (operation != "test.boolean_sink")
                    emitted["value"] = {{"result_id", "subgraph-" + instance},
                                        {"representation", "json"}, {"payload", value}};
                return Json{{"status", "completed"}, {"emitted_results", std::move(emitted)}};
            });
        require(result.value("status", std::string{}) == "completed" &&
                result.at("operations").size() == 5 && invoked_scopes.size() == 2,
                "saved reusable body did not execute through the shared operation runner");
        project.close();

        auto reopened_project = Project::open({project_path, Json::object()});
        require(reopened_project.get_workflow().to_json() == exported,
                "saved subgraph definition did not survive reopening its project");
        reopened_project.validate();
        reopened_project.close();

        auto invalid_previous = reopened;
        invalid_previous.for_each_calls = Json::array({
            { {"id", 7}, {"subgraph_id", "boolean_invert"}, {"version", 1},
              {"max_iterations", 2}, {"max_work_items", 10},
              {"max_output_bytes", 1048576}, {"empty_input_policy", "fail"} }
        });
        const auto recovery_path = test::tmp_projects_dir() /
            "streamfind-workflow-invalid-previous-recovery.duckdb";
        std::filesystem::remove(recovery_path, error);
        auto recovery_project = Project::create({recovery_path, Json::object()});
        recovery_project.set_workflow(invalid_previous);
        recovery_project.set_workflow(reopened, registry);
        require(recovery_project.get_workflow().to_json() == exported,
                "valid workflow could not replace an invalid persisted subgraph call");
        recovery_project.close();

        auto missing_input = reopened;
        missing_input.connections.erase(missing_input.connections.begin());
        bool missing_input_rejected = false;
        try { missing_input.validate(registry); }
        catch (const Error &) { missing_input_rejected = true; }
        require(missing_input_rejected, "call with an unbound required subgraph input was accepted");

        auto recursive = reopened;
        recursive.subgraphs[0]["subgraph_calls"] = Json::array({
            {{"id", 11}, {"subgraph_id", "boolean_invert"}, {"version", 1}}});
        bool recursive_rejected = false;
        try { recursive.validate(registry); }
        catch (const Error &) { recursive_rejected = true; }
        require(recursive_rejected, "recursive subgraph definition was accepted");

        auto wrong_output_type = reopened;
        wrong_output_type.subgraphs[0]["outputs"][0]["schema"]["type"] = "string";
        bool wrong_output_rejected = false;
        try { wrong_output_type.validate(registry); }
        catch (const Error &) { wrong_output_rejected = true; }
        require(wrong_output_rejected, "subgraph output schema mismatch was accepted");

        auto invalid_boundary_position = reopened;
        invalid_boundary_position.subgraphs[0]["input_node_position"] = {{"x", 64}};
        bool invalid_boundary_position_rejected = false;
        try { invalid_boundary_position.validate(registry); }
        catch (const Error &) { invalid_boundary_position_rejected = true; }
        require(invalid_boundary_position_rejected,
                "subgraph boundary position without both numeric coordinates was accepted");

        std::cout << "workflow subgraph contract passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
