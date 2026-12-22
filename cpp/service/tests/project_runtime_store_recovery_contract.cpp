#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "streamfind/project_layout.hpp"
#include "streamfind/fingerprint.hpp"
#include "streamfind/plugin_lockfile.hpp"
#include "streamfind/plugin_registry.hpp"
#include "streamfind/service/project_runtime_manager.hpp"
#include "streamfind/service/result_store.hpp"

namespace streamfind::service::runtime_store_recovery_test {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

void verify_published_port_resolution(const std::filesystem::path &root) {
    using namespace streamfind;
    using namespace streamfind::service;
    const auto layout = ProjectLayout::from_container(root / "port-resolution.sf");
    OperationDefinition source;
    source.id = "test.source";
    source.name = "Source";
    source.plugin = "test";
    source.output_ports = {{"mean", "real_array", "one", {"json"}, false, {{"type", "array"}}},
                           {"baseline", "real_array", "one", {"json"}, false, {{"type", "array"}}}};
    OperationDefinition target;
    target.id = "test.target";
    target.name = "Target";
    target.plugin = "test";
    target.input_ports = {{"signal", "real_array", "one", {"json"}, false, {{"type", "array"}}}};
    OperationRegistry operations;
    operations.register_operation(Operation(source));
    operations.register_operation(Operation(target));
    {
        std::filesystem::create_directories(layout.container());
        ResultStore store(layout.database());
        const auto store_info = store.initialize();
        ProjectOptions options{layout.database(), {}};
        options.result_store_id = store_info.store_id;
        auto project = Project::create(options);
        auto workflow = project.get_workflow().to_json();
        workflow["operations"] = Json::array({
            Json{{"id", 1}, {"operation", source.id}, {"parameters", Json::object()}, {"inputs", Json::object()}},
            Json{{"id", 2}, {"operation", target.id}, {"parameters", Json::object()}, {"inputs", Json::object()}}});
        workflow["connections"] = Json::array({Json{{"source_operation", 1}, {"source_port", "mean"},
            {"target_operation", 2}, {"target_port", "signal"}}});
        project.set_workflow(Workflow::from_json(workflow), operations);
        for (const auto &[id, port, value] : std::vector<std::tuple<std::string, std::string, int>>{
                 {"mean-result", "mean", 3}, {"baseline-result", "baseline", 9}}) {
            const auto lease = store.allocate("test-run", id, "json", "json");
            if (lease.writer) lease.writer->close();
            { std::ofstream output(lease.staging_payload, std::ios::binary | std::ios::trunc);
              output << Json::array({value}).dump(); }
            const auto manifest = store.publish(lease, Json{{"contract_id", "real_array"},
                {"output_port", port}, {"kind", "json"}, {"producer_operation", source.id},
                {"producer_instance", "1"}, {"workflow_revision", project.get_workflow().version}});
            project.register_result_manifest(manifest);
        }
    }
    ProjectRuntimeManager manager(operations);
    manager.open("ports", {layout.database(), {}});
    const auto inventory = manager.current_result_inventory("ports");
    require(inventory.size() == 2, "outputs sharing a contract were collapsed");
    const auto inputs = manager.resolve_workflow_inputs("ports", "2");
    require(inputs.at("signal").at("payload") == Json::array({3}), "wrong published port selected");
    manager.clear_node_results("ports", "2");
    require(manager.resolve_workflow_inputs("ports", "2").at("signal").at("payload") == Json::array({3}),
            "clearing the target prevented resolving its upstream port");
    manager.close("ports");
}

void verify_standalone_variables(const std::filesystem::path &root) {
    using namespace streamfind;
    using namespace streamfind::service;
    const auto layout = ProjectLayout::from_container(root / "variables.sf");
    OperationDefinition variable;
    variable.id = "test.create";
    variable.name = "Create";
    variable.plugin = "test";
    variable.operation_role = "variable";
    variable.variable_action = "create";
    variable.execution_effect = "workflow_state_write";
    variable.cacheable = false;
    variable.parameters = ParameterSchema::from_json(Json::array({
        Json{{"name", "name"}, {"type", {{"type", "string"}}}}}));
    variable.output_ports = {{"values", "real_array", "one", {"json"}, false, {{"type", "array"}}}};
    auto get = variable;
    get.id = "test.get";
    get.variable_action = "get";
    get.execution_effect = "workflow_state_read";
    auto set = variable;
    set.id = "test.set";
    set.variable_action = "set";
    set.input_ports = variable.output_ports;
    auto consumer = OperationDefinition{};
    consumer.id = "test.consume";
    consumer.name = "Consume";
    consumer.plugin = "test";
    consumer.input_ports = variable.output_ports;
    OperationRegistry operations;
    for (const auto &definition : {variable, get, set, consumer})
        operations.register_operation(Operation(definition));
    std::filesystem::create_directories(layout.container());
    ResultStore store(layout.database());
    const auto store_info = store.initialize();
    {
        ProjectOptions options{layout.database(), {}};
        options.result_store_id = store_info.store_id;
        auto project = Project::create(options);
        auto graph = project.get_workflow().to_json();
        graph["operations"] = Json::array({
            Json{{"id", 1}, {"operation", variable.id}, {"parameters", {{"name", "series"}}}},
            Json{{"id", 2}, {"operation", get.id}, {"parameters", {{"name", "series"}}}},
            Json{{"id", 3}, {"operation", consumer.id}, {"parameters", Json::object()}}});
        graph["connections"] = Json::array({Json{{"source_operation", 2}, {"source_port", "values"},
            {"target_operation", 3}, {"target_port", "values"}}});
        project.set_workflow(Workflow::from_json(graph), operations);
        for (const auto &id : {"initial", "updated"}) {
            const auto lease = store.allocate("test-run", id, "json", "json");
            if (lease.writer) lease.writer->close();
            { std::ofstream output(lease.staging_payload, std::ios::binary | std::ios::trunc);
              output << Json::array({id == std::string("initial") ? 1 : 2}).dump(); }
            const auto manifest = store.publish(lease, Json{{"contract_id", "real_array"},
                {"output_port", "values"}, {"kind", "json"}, {"producer_operation", variable.id},
                {"producer_instance", id == std::string("initial") ? "1" : "4"},
                {"workflow_revision", project.get_workflow().version}});
            project.register_result_manifest(manifest);
        }
        project.record_standalone_variable_output(variable, {{"name", "series"}}, "1",
            {{"values", {{"result_id", "initial"}}}});
    }
    ProjectRuntimeManager manager(operations);
    manager.open("variables", {layout.database(), {}});
    const auto first = manager.run_operation("variables", get.id, {{"name", "series"}}, "2");
    require(first.at("emitted_results").at("values").at("result_id") == "initial",
            "standalone Get did not read the created variable");
    static_cast<void>(manager.run_operation("variables", set.id, {{"name", "series"}}, "4",
        {{"values", {{"result_id", "updated"}}}}));
    const auto second = manager.run_operation("variables", get.id, {{"name", "series"}}, "2");
    require(second.at("emitted_results").at("values").at("result_id") == "updated",
            "standalone Get did not read the updated variable");
    require(manager.resolve_workflow_inputs("variables", "3").at("values").at("payload") == Json::array({2}),
            "downstream node did not resolve the Get node's binding");
    manager.close("variables");
}

void verify_scoped_execution(const std::filesystem::path &root) {
    using namespace streamfind;
    using namespace streamfind::service;
    const auto layout = ProjectLayout::from_container(root / "scoped.sf");
    const Json boolean = {{"type", "boolean"}};
    OperationDefinition items;
    items.id = "test.items";
    items.name = items.id;
    items.plugin = "test";
    items.output_ports = {{"items", "test.items", "one", {"json"}, false,
                           {{"type", "array"}, {"items", boolean}}}};
    OperationDefinition source = items;
    source.id = "test.source";
    source.name = source.id;
    source.output_ports = {{"value", "test.boolean", "one", {"json"}, false, boolean}};
    OperationDefinition invert = source;
    invert.id = "test.invert";
    invert.name = invert.id;
    invert.parameters = ParameterSchema::from_json(Json::array({
        Json{{"name", "input"}, {"type", {{"type", "boolean"}}}}}));
    invert.parameters.definitions.push_back({"tag", "Tag", {ParameterType::string}, nullptr, false,
                                             "", Json::object(), ""});
    OperationRegistry operations;
    for (const auto &definition : {items, source, invert})
        operations.register_operation(Operation(definition));

    std::filesystem::create_directories(layout.container());
    ResultStore store(layout.database());
    const auto store_info = store.initialize();
    int revision = 0;
    Json graph;
    {
        ProjectOptions options{layout.database(), {}};
        options.result_store_id = store_info.store_id;
        auto project = Project::create(options);
        graph = project.get_workflow().to_json();
        graph["operations"] = Json::array({
            Json{{"id", 1}, {"operation", items.id}, {"parameters", Json::object()}},
            Json{{"id", 2}, {"operation", source.id}, {"parameters", Json::object()}}});
        graph["subgraphs"] = Json::array({
            Json{{"id", "inner"}, {"version", 1},
                {"inputs", Json::array({Json{{"id", "value"}, {"schema", boolean},
                    {"targets", Json::array({Json{{"operation_id", 10}, {"target_port", "parameter:input"}}})}}})},
                {"outputs", Json::array({Json{{"id", "value"}, {"schema", boolean},
                    {"source_operation", 11}, {"source_port", "value"}}})},
                {"operations", Json::array({
                    Json{{"id", 10}, {"operation", invert.id}, {"parameters", Json::object()}},
                    Json{{"id", 11}, {"operation", invert.id}, {"parameters", Json::object()}}})},
                {"connections", Json::array({Json{{"source_operation", 10}, {"source_port", "value"},
                    {"target_operation", 11}, {"target_port", "parameter:input"}}})}},
            Json{{"id", "loop"}, {"version", 1},
                {"inputs", Json::array({Json{{"id", "item"}, {"schema", boolean},
                    {"targets", Json::array({Json{{"operation_id", 20}, {"target_port", "input:value"}}})}}})},
                {"outputs", Json::array({Json{{"id", "value"}, {"schema", boolean},
                    {"source_operation", 20}, {"source_port", "output:value"}}})},
                {"operations", Json::array()}, {"connections", Json::array()},
                {"subgraph_calls", Json::array({Json{{"id", 20}, {"subgraph_id", "inner"}, {"version", 1}}})}}});
        graph["subgraph_calls"] = Json::array({
            Json{{"id", 4}, {"subgraph_id", "inner"}, {"version", 1}},
            Json{{"id", 5}, {"subgraph_id", "inner"}, {"version", 1}}});
        graph["for_each_calls"] = Json::array({Json{{"id", 3}, {"subgraph_id", "loop"}, {"version", 1},
            {"max_iterations", 2}, {"max_work_items", 20},
            {"empty_input_policy", "fail"}}});
        graph["connections"] = Json::array({
            Json{{"source_operation", 1}, {"source_port", "items"}, {"target_operation", 3}, {"target_port", "input:items"}},
            Json{{"source_operation", 2}, {"source_port", "value"}, {"target_operation", 4}, {"target_port", "input:value"}},
            Json{{"source_operation", 2}, {"source_port", "value"}, {"target_operation", 5}, {"target_port", "input:value"}}});
        project.set_workflow(Workflow::from_json(graph), operations);
        revision = project.get_workflow().version;
        const auto publish = [&](const std::string &result_id, const std::string &instance,
                                 const std::string &port, const Json &value, int version) {
            const auto lease = store.allocate("test-run", result_id, "json", "json");
            if (lease.writer) lease.writer->close();
            { std::ofstream output(lease.staging_payload, std::ios::binary | std::ios::trunc);
              output << value.dump(); }
            const auto manifest = store.publish(lease, Json{{"contract_id", "test.boolean"},
                {"output_port", port}, {"kind", "json"}, {"producer_instance", instance},
                {"producer_operation", instance == "1" ? items.id : instance == "2" ? source.id : invert.id},
                {"workflow_revision", version}});
            project.register_result_manifest(manifest);
        };
        publish("items", "1", "items", Json::array({true, false}), revision);
        publish("source", "2", "value", true, revision);
        const auto expanded = project.get_workflow().expand_subgraphs(&operations);
        require(expanded.for_each_runtime.size() == 1, "expected one expanded loop");
        const auto &loop = expanded.for_each_runtime.front();
        const auto first = std::find_if(loop.operations.begin(), loop.operations.end(), [](const auto &op) {
            return op.scope_path.ends_with("/node:10");
        });
        require(first != loop.operations.end(), "nested loop function was not expanded");
        const auto keys = workflow_for_each_keys(loop, Json::array({true, false}));
        for (std::size_t index = 0; index < keys.size(); ++index) {
            const auto scoped = workflow_iteration_operation(*first, index, keys[index]);
            publish("nested-" + std::to_string(index), scoped.id, "value", index == 0 ? false : true,
                    index == 0 ? revision : revision - 1);
        }
        project.clear_workflow_history();
        const auto inventory = project.get_result_inventory();
        require(std::any_of(inventory.begin(), inventory.end(), [](const auto &result) {
            return result.value("result_id", std::string{}) == "nested-0";
        }), "clearing history removed a loop result");
    }
    ProjectRuntimeManager manager(operations);
    manager.open("scoped", {layout.database(), {}});
    std::string id, path, number;
    Json parameters;
    const auto call = [&](const std::string &scope_path, const std::string &node, const Json &iterations) {
        return manager.resolve_scoped_operation("scoped", invert.id, node,
            Json{{"path", scope_path}, {"iterations", iterations}}, id, path, number, parameters);
    };
    auto inputs = call("call:4/subgraph:inner@1", "10", Json::array());
    const auto first_call_id = id;
    require(inputs.at("parameter:input") == true, "function input did not resolve");
    inputs = call("call:5/subgraph:inner@1", "10", Json::array());
    require(id != first_call_id && inputs.at("parameter:input") == true, "repeated calls shared an identity");
    const std::string loop_path = "for_each:3/subgraph:loop@1";
    const std::string function_path = loop_path + "/call:20/subgraph:inner@1";
    const auto iteration = [&](std::size_t index) {
        const std::string key = index == 0 ? "true" : "false";
        return Json::array({Json{{"loop_path", loop_path}, {"index", index}, {"key", fingerprint::hash(key)}}});
    };
    inputs = call(function_path, "10", iteration(0));
    require(inputs.at("parameter:input") == true, "first loop item did not reach nested function");
    const auto first_iteration_id = id;
    inputs = call(function_path, "10", iteration(1));
    require(id != first_iteration_id && inputs.at("parameter:input") == false, "second loop item was not isolated");
    inputs = call(function_path, "11", iteration(0));
    require(inputs.at("parameter:input") == false, "nested upstream result did not resolve");
    bool stale_rejected = false;
    try { static_cast<void>(call(function_path, "11", iteration(1))); }
    catch (const std::exception &error) {
        stale_rejected = std::string(error.what()).find("Missing published input") != std::string::npos;
    }
    require(stale_rejected, "stale nested result was accepted");
    bool selection_required = false;
    try { static_cast<void>(call(function_path, "10", Json::array())); }
    catch (const std::exception &error) {
        selection_required = std::string(error.what()).find("Select an iteration") != std::string::npos;
    }
    require(selection_required, "missing iteration was accepted");
    auto edited = manager.workflow_definition("scoped").at("workflow");
    edited["subgraphs"][0]["operations"][1]["parameters"]["tag"] = "edited";
    const auto saved = manager.save_workflow("scoped", edited);
    require(saved.at("workflow").at("metadata").at("version").get<int>() > revision,
            "execution edit did not advance revision");
    inputs = call(function_path, "10", iteration(1));
    require(inputs.at("parameter:input") == false, "unchanged loop input was rejected after editing");
    stale_rejected = false;
    try { static_cast<void>(call(function_path, "11", iteration(0))); }
    catch (const std::exception &error) {
        stale_rejected = std::string(error.what()).find("Missing published input") != std::string::npos;
    }
    require(stale_rejected, "changed upstream function result was reused");
    edited = saved.at("workflow");
    edited["connections"][0]["source_port"] = "items";
    edited["for_each_calls"][0]["max_iterations"] = 3;
    const auto changed_loop = manager.save_workflow("scoped", edited);
    require(changed_loop.at("workflow").at("metadata").at("version").get<int>() >
            saved.at("workflow").at("metadata").at("version").get<int>(), "loop edit did not advance revision");
    stale_rejected = false;
    try { static_cast<void>(call(function_path, "11", iteration(0))); }
    catch (const std::exception &error) {
        stale_rejected = std::string(error.what()).find("Missing published input") != std::string::npos;
    }
    require(stale_rejected, "changed loop result was reused");
    manager.close("scoped");
}

}

using streamfind::service::runtime_store_recovery_test::require;

int main() {
    const auto root = std::filesystem::path(STREAMFIND_TEST_PROJECTS_DIR) / "project-container-contract";
    const auto container = root / "run with ünicode.v2.sf";
    const auto layout = streamfind::ProjectLayout::from_container(container);
    std::error_code error;
    std::filesystem::remove_all(root, error);
    try {
        std::filesystem::create_directories(root);
        streamfind::service::runtime_store_recovery_test::verify_published_port_resolution(root);
        streamfind::service::runtime_store_recovery_test::verify_standalone_variables(root);
        streamfind::service::runtime_store_recovery_test::verify_scoped_execution(root);
        streamfind::OperationRegistry operations;
        streamfind::service::ProjectRuntimeManager first(operations);
        streamfind::service::ProjectRuntimeManager second(operations);
        const auto created = first.create("container-session", {layout.database(), {}});
        require(created.project_path == streamfind::path_to_utf8(layout.container()),
                "service did not report the canonical project folder");
        require(std::filesystem::is_regular_file(layout.database()),
                "project database was not created inside the .sf folder");
        require(std::filesystem::is_regular_file(layout.data() / "store.json"),
                "result store was not created under .sf/data");
        const auto store = streamfind::service::ResultStore(layout.database()).inspect(false, false);
        require(store.status == streamfind::service::ResultStoreStatus::ready && !store.store_id.empty(),
                "new project result-store manifest is invalid");

        bool duplicate_rejected = false;
        try {
            static_cast<void>(first.create("duplicate-session", {layout.database(), {}}));
        } catch (const std::exception &exception) {
            const std::string message = exception.what();
            duplicate_rejected = message.find("already exists") != std::string::npos ||
                                 message.find("already open") != std::string::npos;
        }
        require(duplicate_rejected && std::filesystem::is_regular_file(layout.database()) &&
                    std::filesystem::is_regular_file(layout.data() / "store.json"),
                "duplicate creation was not rejected without changing the existing container");

        bool missing_parent_rejected = false;
        const auto missing_parent_container = root / "missing-parent" / "invalid.sf";
        try {
            static_cast<void>(first.create("missing-parent-session",
                {streamfind::ProjectLayout::from_container(missing_parent_container).database(), {}}));
        } catch (const std::exception &exception) {
            missing_parent_rejected = std::string(exception.what()).find("parent folder does not exist") != std::string::npos;
        }
        require(missing_parent_rejected && !std::filesystem::exists(missing_parent_container.parent_path()),
                "creation with a missing parent was not safely rejected");

        bool legacy_path_rejected = false;
        try {
            static_cast<void>(streamfind::ProjectLayout::from_container(root / "legacy.duckdb"));
        } catch (const std::exception &exception) {
            legacy_path_rejected = std::string(exception.what()).find("matching streamfind release") != std::string::npos;
        }
        require(legacy_path_rejected,
                "legacy DuckDB paths do not explain the no-migration rebuild procedure");

        const auto copy_layout = streamfind::ProjectLayout::from_container(root / "copy.sf");
        const auto copied = first.copy_project("container-session", copy_layout.container());
        require(copied.value("project_path", "") == streamfind::path_to_utf8(copy_layout.container()) &&
                    copied.at("session_id").is_null(),
                "project copy did not return the new container path without attaching a session");
        const auto copied_store = streamfind::service::ResultStore(copy_layout.database()).inspect(false, false);
        require(copied_store.status == streamfind::service::ResultStoreStatus::ready &&
                    copied_store.store_id != store.store_id && copied_store.published_count == 0,
                "project copy did not receive a distinct, empty result store");
        const auto copied_project = second.open("copied-session", {copy_layout.database(), {}});
        require(copied_project.session_id == "copied-session",
                "project copy did not reopen with its deterministic descriptor");
        second.close("copied-session");

        const auto same = first.open("another-session-id", {layout.database(), {}});
        require(same.session_id == "container-session",
                "opening the same folder did not reuse its existing service session");
        bool cross_service_rejected = false;
        try {
            static_cast<void>(second.open("competing-session", {layout.database(), {}}));
        } catch (const std::exception &exception) {
            cross_service_rejected = std::string(exception.what()).find("already open") != std::string::npos;
        }
        require(cross_service_rejected, "a second service acquired an already-open project container");

        const auto original_manifest = layout.data() / "store.json";
        std::ifstream input(original_manifest, std::ios::binary);
        const std::string original((std::istreambuf_iterator<char>(input)), {});
        first.close("container-session");

        auto altered = streamfind::Json::parse(original);
        altered["store_id"] = "store-from-another-container";
        {
            std::ofstream output(original_manifest, std::ios::binary | std::ios::trunc);
            output << altered.dump(2) << '\n';
        }
        bool mismatch_rejected = false;
        try {
            static_cast<void>(second.open("mismatch-session", {layout.database(), {}}));
        } catch (const std::exception &exception) {
            mismatch_rejected = std::string(exception.what()).find("do not belong to the same .sf container") != std::string::npos;
        }
        require(mismatch_rejected, "database and result-store identity mismatch was not reported");
        {
            std::ifstream check(original_manifest, std::ios::binary);
            const std::string unchanged((std::istreambuf_iterator<char>(check)), {});
            require(unchanged == altered.dump(2) + "\n",
                    "failed project open modified the mismatched result-store manifest");
        }

        {
            std::ofstream output(original_manifest, std::ios::binary | std::ios::trunc);
            output << original;
        }
        const auto reopened = second.open("reopened-session", {layout.database(), {}});
        require(reopened.session_id == "reopened-session",
                "the second service could not open the project after the first closed it");
        second.close("reopened-session");

        const auto registry_path = root / "registry.json";
        streamfind::write_plugin_registry_atomic(registry_path, streamfind::PluginRegistry{
            1, 7, {streamfind::InstalledPlugin{"native.plugin.sensors", "0.8.0",
                streamfind::native_plugin_platform(), root / "installed-sensors", "sha256:sensors",
                "local", "verified", true}}});
        const auto configuration_path = root / "streamfind.json";
        {
            std::ofstream output(configuration_path, std::ios::binary | std::ios::trunc);
            output << streamfind::Json{{"registry_path", registry_path.generic_string()}}.dump(2) << '\n';
        }
        streamfind::write_plugin_lockfile_atomic(layout.container() / "project.extensions.lock.json",
            streamfind::PluginLockfile{1, {streamfind::PluginLockEntry{
                "native.plugin.sensors", "0.8.0", "sha256:sensors", 3, 0, {}, {}}}});
        streamfind::OperationRegistry locked_operations;
        streamfind::service::ProjectRuntimeManager locked(locked_operations, configuration_path);
        const auto locked_open = locked.open("locked-session", {layout.database(), {}});
        require(locked_open.session_id == "locked-session", "matching project plugin lockfile was rejected");
        locked.close("locked-session");
        streamfind::write_plugin_lockfile_atomic(layout.container() / "project.extensions.lock.json",
            streamfind::PluginLockfile{1, {streamfind::PluginLockEntry{
                "native.plugin.sensors", "0.8.1", "sha256:sensors", 3, 0, {}, {}}}});
        bool lock_mismatch_rejected = false;
        try {
            static_cast<void>(locked.open("mismatched-lock-session", {layout.database(), {}}));
        } catch (const std::exception &exception) {
            lock_mismatch_rejected = std::string(exception.what()).find("does not match") != std::string::npos;
        }
        require(lock_mismatch_rejected, "project plugin lockfile mismatch was not rejected");

        std::filesystem::remove_all(root, error);
        std::cout << "project container ownership and store identity contract passed\n";
        return 0;
    } catch (const std::exception &exception) {
        std::filesystem::remove_all(root, error);
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
