#include "streamfind/project.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace streamfind::workflow_subgraph_detail {

using Json = streamfind::Json;

struct Endpoint {
    std::string operation_id;
    std::string port;
};

struct ExpandedScope {
    std::vector<WorkflowOperation> operations;
    std::vector<WorkflowConnection> connections;
    Json control_connections = Json::array();
    std::map<std::string, std::vector<Endpoint>> outputs;
    std::map<std::string, std::vector<Endpoint>> inputs;
    std::vector<WorkflowExecutionDependency> execution_dependencies;
    Json conditional_runtime = Json::array();
    std::vector<WorkflowForEachRuntime> for_each_runtime;
};

struct Definition {
    const Json *value{nullptr};
    std::string id;
    int version{0};
};

std::string fail_message(const std::string &message) {
    return "Invalid workflow subgraph: " + message;
}

std::string definition_key(const std::string &id, int version) {
    return id + "\n" + std::to_string(version);
}

std::string loop_operation_id(const std::string &runtime_id) {
    std::string suffix;
    suffix.reserve(runtime_id.size());
    for (const auto character : runtime_id)
        suffix.push_back(std::isalnum(static_cast<unsigned char>(character)) ? character : '_');
    return "streamfind.workflow.for_each_" + suffix;
}

std::string required_string(const Json &value, const char *key, const std::string &where) {
    const auto item = value.find(key);
    if (item == value.end() || !item->is_string() || item->get<std::string>().empty())
        throw Error(ErrorCode::WorkflowValidation, fail_message(where + " requires non-empty " + key));
    return item->get<std::string>();
}

std::string numeric_id(const Json &value, const std::string &where) {
    if (!value.is_number_integer() || value.get<std::int64_t>() < 1)
        throw Error(ErrorCode::WorkflowValidation, fail_message(where + " must be a positive integer"));
    return std::to_string(value.get<std::int64_t>());
}

std::string call_port(const std::string &port, const std::string &prefix,
                     const std::string &where) {
    const auto marker = prefix + ":";
    if (port.rfind(marker, 0) != 0 || port.size() == marker.size())
        throw Error(ErrorCode::WorkflowValidation,
                    fail_message(where + " must use the " + marker + "<id> form"));
    return port.substr(marker.size());
}

bool allowed_fields(const Json &value, const std::set<std::string> &allowed,
                    const std::string &where) {
    if (!value.is_object())
        throw Error(ErrorCode::WorkflowValidation, fail_message(where + " must be an object"));
    for (auto item = value.begin(); item != value.end(); ++item)
        if (!allowed.contains(item.key()))
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " has unknown field " + item.key()));
    return true;
}

std::string schema_type(const Json &schema, const std::string &where) {
    if (!schema.is_object() || !schema.contains("type") || !schema.at("type").is_string() ||
        schema.at("type").get<std::string>().empty())
        throw Error(ErrorCode::WorkflowValidation,
                    fail_message(where + " requires a schema with a non-empty type"));
    return schema.at("type").get<std::string>();
}

std::string normalized_base_schema_type(const Json &schema, const std::string &where) {
    auto type = schema_type(schema, where);
    if (type == "number") type = "real";
    if (type != "array") return type;
    const auto items = schema.find("items");
    if (items == schema.end()) return "array<?>";
    return "array<" + normalized_base_schema_type(*items, where + " items") + ">";
}

std::uint64_t stable_hash(const std::string &value) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto character : value) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ull;
    }
    return hash;
}

class Expander {
public:
    Expander(const Workflow &workflow, const OperationRegistry *registry,
             bool allow_unbound_root_inputs)
        : registry_(registry), allow_unbound_root_inputs_(allow_unbound_root_inputs) {
        if (!workflow.subgraphs.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("subgraphs must be an array"));
        if (!workflow.subgraph_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("subgraph_calls must be an array"));
        if (!workflow.conditional_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("conditional_calls must be an array"));
        if (!workflow.control_connections.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("control_connections must be an array"));
        if (!workflow.for_each_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("for_each_calls must be an array"));
        for (const auto &item : workflow.subgraphs) {
            allowed_fields(item, {"id", "version", "inputs", "outputs", "operations",
                                  "connections", "control_connections", "subgraph_calls", "conditional_calls",
                                  "for_each_calls", "input_node_position",
                                  "output_node_position"}, "definition");
            const auto id = required_string(item, "id", "definition");
            if (!item.contains("version") || !item.at("version").is_number_integer() ||
                item.at("version").get<int>() < 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("definition " + id + " requires a positive version"));
            const auto version = item.at("version").get<int>();
            for (const auto *position_key : {"input_node_position", "output_node_position"}) {
                if (!item.contains(position_key)) continue;
                const auto &position = item.at(position_key);
                if (!position.is_object() || position.size() != 2 ||
                    !position.contains("x") || !position.contains("y") ||
                    !position.at("x").is_number() || !position.at("y").is_number())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("definition " + id + " " + position_key +
                                             " requires numeric x and y"));
            }
            if (!item.contains("inputs") || !item.at("inputs").is_array() ||
                !item.contains("outputs") || !item.at("outputs").is_array() ||
                !item.contains("operations") || !item.at("operations").is_array() ||
                !item.contains("connections") || !item.at("connections").is_array() ||
                (item.contains("subgraph_calls") && !item.at("subgraph_calls").is_array()) ||
                (item.contains("conditional_calls") && !item.at("conditional_calls").is_array()) ||
                (item.contains("control_connections") && !item.at("control_connections").is_array()) ||
                (item.contains("for_each_calls") && !item.at("for_each_calls").is_array()))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("definition " + id + " requires inputs, outputs, operations, and connections arrays"));
            const auto key = definition_key(id, version);
            if (!definitions_.emplace(key, Definition{&item, id, version}).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("duplicate definition " + id + " version " + std::to_string(version)));
        }
        if (workflow.operations.size() + workflow.subgraph_calls.size() +
                workflow.conditional_calls.size() + workflow.for_each_calls.size() > kMaximumExpandedNodes)
            throw Error(ErrorCode::WorkflowValidation, fail_message("root node count exceeds the execution limit"));
        for (const auto &operation : workflow.operations) {
            const auto id = numeric_id(Json(std::stoll(operation.id)), "workflow operation id");
            used_ids_.insert(id);
        }
        for (const auto &call : workflow.subgraph_calls) {
            if (!call.is_object() || !call.contains("id"))
                throw Error(ErrorCode::WorkflowValidation, fail_message("call requires an id"));
            used_ids_.insert(numeric_id(call.at("id"), "subgraph call id"));
        }
        for (const auto &call : workflow.conditional_calls) {
            if (!call.is_object() || !call.contains("id"))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call requires an id"));
            used_ids_.insert(numeric_id(call.at("id"), "conditional call id"));
        }
        for (const auto &call : workflow.for_each_calls) {
            if (!call.is_object() || !call.contains("id"))
                throw Error(ErrorCode::WorkflowValidation, fail_message("for_each call requires an id"));
            used_ids_.insert(numeric_id(call.at("id"), "for_each call id"));
        }
    }

    Workflow expand(const Workflow &workflow) {
        const auto scope = expand_scope(Json{{"operations", operations_json(workflow.operations)},
                                             {"connections", connections_json(workflow.connections)},
                                             {"control_connections", workflow.control_connections},
                                             {"subgraph_calls", workflow.subgraph_calls},
                                             {"conditional_calls", workflow.conditional_calls},
                                             {"for_each_calls", workflow.for_each_calls}}, "", 0, {}, "");
        Workflow output = workflow;
        output.operations = scope.operations;
        output.connections = scope.connections;
        output.control_connections = scope.control_connections;
        output.execution_dependencies = scope.execution_dependencies;
        output.conditional_runtime = scope.conditional_runtime;
        output.for_each_runtime = scope.for_each_runtime;
        output.subgraphs = Json::array();
        output.subgraph_calls = Json::array();
        output.conditional_calls = Json::array();
        output.for_each_calls = Json::array();
        return output;
    }

private:
    static constexpr std::size_t kMaximumExpandedNodes = 10000;
    static constexpr std::size_t kMaximumDepth = 16;

    // Match the canvas's dependency order, breaking ties by local node id.
    static std::map<std::string, std::size_t> canvas_numbers(const Json &graph) {
        std::map<std::string, std::size_t> incoming, numbers;
        std::map<std::string, std::vector<std::string>> outgoing;
        for (const auto *field : {"operations", "for_each_calls", "conditional_calls", "subgraph_calls"})
            if (graph.contains(field) && graph.at(field).is_array())
                for (const auto &node : graph.at(field))
                    if (node.is_object() && node.contains("id"))
                        incoming.emplace(numeric_id(node.at("id"), "canvas node id"), 0);
        const auto edge = [&](const Json &value) {
            if (!value.is_object() || !value.contains("source_operation") ||
                !value.contains("target_operation")) return;
            const auto source = numeric_id(value.at("source_operation"), "canvas source");
            const auto target = numeric_id(value.at("target_operation"), "canvas target");
            if (incoming.contains(source) && incoming.contains(target)) {
                outgoing[source].push_back(target);
                ++incoming[target];
            }
        };
        for (const auto *field : {"connections", "control_connections"})
            if (graph.contains(field) && graph.at(field).is_array())
                for (const auto &connection : graph.at(field)) edge(connection);
        if (graph.contains("conditional_calls"))
            for (const auto &call : graph.at("conditional_calls"))
                if (call.contains("condition") && call.at("condition").is_object()) {
                    auto condition = call.at("condition");
                    condition["target_operation"] = call.at("id");
                    edge(condition);
                }
        const auto less_id = [](const std::string &a, const std::string &b) {
            return std::stoull(a) < std::stoull(b);
        };
        std::vector<std::string> ready;
        for (const auto &[id, count] : incoming) if (count == 0) ready.push_back(id);
        while (!ready.empty()) {
            std::sort(ready.begin(), ready.end(), less_id);
            const auto id = ready.front();
            ready.erase(ready.begin());
            numbers[id] = numbers.size() + 1;
            for (const auto &target : outgoing[id])
                if (--incoming[target] == 0) ready.push_back(target);
        }
        std::vector<std::string> rest;
        for (const auto &[id, _] : incoming) if (!numbers.contains(id)) rest.push_back(id);
        std::sort(rest.begin(), rest.end(), less_id);
        for (const auto &id : rest) numbers[id] = numbers.size() + 1;
        return numbers;
    }

    static Json operations_json(const std::vector<WorkflowOperation> &operations) {
        Json result = Json::array();
        for (const auto &operation : operations) result.push_back(operation.to_json());
        return result;
    }

    static Json connections_json(const std::vector<WorkflowConnection> &connections) {
        Json result = Json::array();
        for (const auto &connection : connections) result.push_back(connection.to_json());
        return result;
    }

    std::string allocate_id(const std::string &path) {
        constexpr std::uint64_t prefix = 1ull << 52;
        constexpr std::uint64_t mask = prefix - 1;
        auto candidate = prefix | (stable_hash(path) & mask);
        while (used_ids_.contains(std::to_string(candidate))) {
            if (candidate == static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                candidate = prefix;
            else
                ++candidate;
        }
        const auto id = std::to_string(candidate);
        used_ids_.insert(id);
        return id;
    }

    std::string actual_type(const Endpoint &endpoint, bool source,
                            const std::string &where) const {
        if (!registry_)
            return {};
        const auto dynamic_key = endpoint.operation_id + "\n" + (source ? "output:" : "input:") + endpoint.port;
        if (const auto dynamic = dynamic_port_schemas_.find(dynamic_key);
            dynamic != dynamic_port_schemas_.end())
            return schema_type(dynamic->second, where + " dynamic port " + endpoint.port);
        const auto mapped_operation = operation_for_id_.find(endpoint.operation_id);
        const auto *operation = registry_->find(operation_for_id_.at(endpoint.operation_id));
        if (!operation)
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references an unavailable operation"));
        const auto &definition = operation->definition();
        if (source) {
            const auto port = std::find_if(definition.output_ports.begin(), definition.output_ports.end(),
                [&](const auto &candidate) { return candidate.id == endpoint.port; });
            if (port == definition.output_ports.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message(where + " references unknown output " + endpoint.port));
            return schema_type(port->schema, where + " output " + endpoint.port);
        }
        const auto port = std::find_if(definition.input_ports.begin(), definition.input_ports.end(),
            [&](const auto &candidate) { return candidate.id == endpoint.port; });
        if (port != definition.input_ports.end())
            return schema_type(port->schema, where + " input " + endpoint.port);
        const auto parameter = std::find_if(definition.parameters.definitions.begin(),
            definition.parameters.definitions.end(), [&](const auto &candidate) {
                return "parameter:" + candidate.name == endpoint.port;
            });
        if (parameter == definition.parameters.definitions.end())
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references unknown input " + endpoint.port));
        switch (parameter->type.kind) {
        case ParameterType::string: return "string";
        case ParameterType::integer: return "integer";
        case ParameterType::real: return "real";
        case ParameterType::boolean: return "boolean";
        case ParameterType::array: return "array";
        case ParameterType::object: return "object";
        case ParameterType::table: return "table";
        case ParameterType::json_value: return "json";
        }
        throw Error(ErrorCode::WorkflowValidation, fail_message(where + " has an unsupported input type"));
    }

    void check_declared_type(const Json &schema, const Endpoint &endpoint, bool source,
                             const std::string &where) const {
        const auto declared = schema_type(schema, where);
        const auto actual = actual_type(endpoint, source, where);
        const auto normalized = [](const std::string &type) { return type == "number" ? "real" : type; };
        bool conversion_input = false;
        if (!source && registry_) {
            const auto mapped = operation_for_id_.find(endpoint.operation_id);
            const auto *operation = mapped == operation_for_id_.end() ? nullptr : registry_->find(mapped->second);
            if (operation) for (const auto &port : operation->definition().input_ports)
                if (port.id == endpoint.port && port.schema.value("x-streamfind-accept-scalar-conversion", false))
                    conversion_input = declared == "integer" || declared == "real" || declared == "number" ||
                        declared == "boolean" || declared == "string" || declared == "path" || declared == "json";
        }
        if (!actual.empty() && normalized(actual) != normalized(declared) && !conversion_input)
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " declares type " + declared + " but maps to " + actual));
    }

    Json output_schema(const Endpoint &endpoint, const std::string &where) const {
        if (!registry_)
            return Json::object();
        const auto dynamic_key = endpoint.operation_id + "\noutput:" + endpoint.port;
        if (const auto dynamic = dynamic_port_schemas_.find(dynamic_key);
            dynamic != dynamic_port_schemas_.end())
            return dynamic->second;
        const auto mapped = operation_for_id_.find(endpoint.operation_id);
        if (mapped == operation_for_id_.end())
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references an unavailable output operation"));
        const auto *operation = registry_->find(mapped->second);
        if (!operation)
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references an unavailable operation"));
        const auto &ports = operation->definition().output_ports;
        const auto port = std::find_if(ports.begin(), ports.end(), [&](const auto &candidate) {
            return candidate.id == endpoint.port;
        });
        if (port == ports.end())
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references unknown output " + endpoint.port));
        return port->schema;
    }

    ExpandedScope expand_scope(const Json &graph, const std::string &scope_path,
                               std::size_t depth, std::vector<std::string> stack,
                               const std::string &number_prefix) {
        if (depth > kMaximumDepth)
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message("nested call depth exceeds " + std::to_string(kMaximumDepth)));
        if (!graph.is_object() || !graph.contains("operations") || !graph.at("operations").is_array() ||
            !graph.contains("connections") || !graph.at("connections").is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("graph scope requires operations and connections arrays"));
        const auto calls = graph.value("subgraph_calls", Json::array());
        if (!calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("subgraph_calls must be an array"));
        const auto conditional_calls = graph.value("conditional_calls", Json::array());
        if (!conditional_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("conditional_calls must be an array"));
        const auto control_connections = graph.value("control_connections", Json::array());
        if (!control_connections.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("control_connections must be an array"));
        const auto for_each_calls = graph.value("for_each_calls", Json::array());
        if (!for_each_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation, fail_message("for_each_calls must be an array"));
        if (graph.at("operations").size() + calls.size() + conditional_calls.size() +
                for_each_calls.size() > kMaximumExpandedNodes)
            throw Error(ErrorCode::WorkflowValidation, fail_message("graph scope exceeds the node limit"));

        std::map<std::string, WorkflowOperation> local_operations;
        std::map<std::string, std::string> global_operation_ids;
        std::set<std::string> local_ids;
        const auto numbers = canvas_numbers(graph);
        const auto number_for = [&](const std::string &id) {
            return number_prefix + std::to_string(numbers.at(id));
        };
        for (const auto &item : graph.at("operations")) {
            auto operation = WorkflowOperation::from_json(item);
            if (!local_ids.insert(operation.id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("duplicate node id " + operation.id + " in one graph scope"));
            const auto local_id = operation.id;
            operation.node_number = number_for(local_id);
            if (scope_path.empty()) {
                global_operation_ids.emplace(local_id, local_id);
            } else {
                operation.scope_path = scope_path + "/node:" + local_id;
                operation.id = allocate_id(operation.scope_path);
                global_operation_ids.emplace(local_id, operation.id);
            }
            operation_for_id_[operation.id] = operation.operation;
            local_operations.emplace(local_id, std::move(operation));
        }

        struct LocalCall {
            std::string id;
            std::string definition;
            std::string path;
            std::string entry;
            std::string exit;
            ExpandedScope expanded;
        };
        struct LocalBranch {
            std::string id;
            std::string key;
            std::string runtime_id;
            std::string condition_operation;
            std::string condition_port;
        };
        struct LocalLoop {
            std::string id;
            std::string runtime_id;
            std::string definition;
            std::string subgraph_id;
            int version{0};
            std::size_t max_iterations{0};
            std::size_t max_work_items{0};
            std::string key_field;
            Json key_values = nullptr;
            ExpandedScope body;
        };
        std::map<std::string, LocalCall> local_calls;
        for (const auto &item : calls) {
            allowed_fields(item, {"id", "subgraph_id", "version", "position"}, "call");
            if (!item.contains("id"))
                throw Error(ErrorCode::WorkflowValidation, fail_message("call requires an id"));
            const auto id = numeric_id(item.at("id"), "subgraph call id");
            if (!local_ids.insert(id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("duplicate node id " + id + " in one graph scope"));
            const auto subgraph_id = required_string(item, "subgraph_id", "call " + id);
            if (!item.contains("version") || !item.at("version").is_number_integer() ||
                item.at("version").get<int>() < 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("call " + id + " requires a positive pinned version"));
            const auto version = item.at("version").get<int>();
            const auto key = definition_key(subgraph_id, version);
            const auto definition = definitions_.find(key);
            if (definition == definitions_.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("call " + id + " references missing definition " + subgraph_id +
                                         " version " + std::to_string(version)));
            if (std::find(stack.begin(), stack.end(), key) != stack.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("recursive definition call detected for " + subgraph_id));
            auto nested_stack = stack;
            nested_stack.push_back(key);
            const auto child_path = (scope_path.empty() ? std::string{} : scope_path + "/") +
                "call:" + id + "/subgraph:" + subgraph_id + "@" + std::to_string(version);
            auto expanded = expand_scope(*definition->second.value, child_path, depth + 1,
                                         std::move(nested_stack), number_for(id) + ".");
            const auto entry = allocate_id(child_path + "/entry");
            const auto exit = allocate_id(child_path + "/exit");
            local_calls.emplace(id, LocalCall{id, key, child_path, entry, exit, std::move(expanded)});
        }

        std::map<std::string, LocalBranch> local_branches;
        for (const auto &item : conditional_calls) {
            allowed_fields(item, {"id", "condition", "position"},
                           "conditional call");
            if (!item.contains("id"))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call requires an id"));
            const auto id = numeric_id(item.at("id"), "conditional call id");
            if (!local_ids.insert(id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("duplicate node id " + id + " in one graph scope"));
            if (!item.contains("condition") || !item.at("condition").is_object())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call " + id + " requires a condition endpoint"));
            allowed_fields(item.at("condition"), {"source_operation", "source_port"},
                           "conditional condition");
            if (!item.at("condition").contains("source_operation") ||
                !item.at("condition").contains("source_port"))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call " + id + " condition requires source_operation and source_port"));
            if (item.contains("position") &&
                (!item.at("position").is_object() || item.at("position").size() != 2 ||
                 !item.at("position").contains("x") || !item.at("position").contains("y") ||
                 !item.at("position").at("x").is_number() ||
                 !item.at("position").at("y").is_number()))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call " + id + " position requires numeric x and y"));

            LocalBranch branch;
            branch.id = id;
            branch.key = (scope_path.empty() ? std::string{} : scope_path + "/") +
                         "conditional:" + id;
            branch.runtime_id = scope_path.empty() ? id : allocate_id(branch.key + "/node:" + id);
            operation_for_id_[branch.runtime_id] = "streamfind.controls.if";
            branch.condition_operation = numeric_id(item.at("condition").at("source_operation"),
                                                    "conditional condition source_operation");
            branch.condition_port = required_string(item.at("condition"), "source_port",
                                                    "conditional condition");
            local_branches.emplace(id, std::move(branch));
        }

        std::map<std::string, LocalLoop> local_loops;
        for (const auto &item : for_each_calls) {
            allowed_fields(item, {"id", "subgraph_id", "version", "max_iterations",
                                  "max_work_items", "key_field", "key_values",
                                  "empty_input_policy", "position"}, "for_each call");
            if (!item.contains("id"))
                throw Error(ErrorCode::WorkflowValidation, fail_message("for_each call requires an id"));
            const auto id = numeric_id(item.at("id"), "for_each call id");
            if (!local_ids.insert(id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("duplicate node id " + id + " in one graph scope"));
            const auto subgraph_id = required_string(item, "subgraph_id", "for_each call " + id);
            if (!item.contains("version") || !item.at("version").is_number_integer() ||
                item.at("version").get<int>() < 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + id + " requires a positive pinned version"));
            const auto version = item.at("version").get<int>();
            const auto key = definition_key(subgraph_id, version);
            const auto definition = definitions_.find(key);
            if (definition == definitions_.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + id + " references missing definition " +
                                         subgraph_id + " version " + std::to_string(version)));
            if (std::find(stack.begin(), stack.end(), key) != stack.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("recursive definition call detected for " + subgraph_id));
            const auto bounded_integer = [&](const char *name, std::int64_t maximum) {
                if (!item.contains(name) || !item.at(name).is_number_integer())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each call " + id + " requires integer " + name));
                const auto value = item.at(name).get<std::int64_t>();
                if (value < 1 || value > maximum)
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each call " + id + " " + name + " must be from 1 to " +
                                             std::to_string(maximum)));
                return value;
            };
            const auto max_iterations = bounded_integer("max_iterations", 10000);
            const auto max_work_items = bounded_integer("max_work_items", 1000000);
            if (!item.contains("empty_input_policy") || !item.at("empty_input_policy").is_string() ||
                item.at("empty_input_policy") != "fail")
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + id + " requires empty_input_policy=fail"));
            std::string key_field;
            if (item.contains("key_field")) {
                if (!item.at("key_field").is_string() || item.at("key_field").get<std::string>().empty())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each call " + id + " key_field must be a non-empty string"));
                key_field = item.at("key_field").get<std::string>();
            }
            Json key_values = nullptr;
            if (item.contains("key_values")) {
                if (!item.at("key_values").is_array() || item.at("key_values").empty() ||
                    item.at("key_values").size() > max_iterations || !key_field.empty())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each call " + id +
                                    " key_values must be a non-empty array within max_iterations and cannot be combined with key_field"));
                std::set<std::string> unique_keys;
                for (const auto &value : item.at("key_values")) {
                    if (!value.is_string() || value.get<std::string>().empty() ||
                        !unique_keys.insert(value.get<std::string>()).second)
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("for_each call " + id +
                                        " key_values must contain unique non-empty strings"));
                }
                key_values = item.at("key_values");
            }
            if (item.contains("position") &&
                (!item.at("position").is_object() || item.at("position").size() != 2 ||
                 !item.at("position").contains("x") || !item.at("position").contains("y") ||
                 !item.at("position").at("x").is_number() ||
                 !item.at("position").at("y").is_number()))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + id + " position requires numeric x and y"));

            const auto &body_definition = *definition->second.value;
            for (const auto *field : {"conditional_calls", "for_each_calls"})
                if (!body_definition.value(field, Json::array()).empty())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("control structures nested in a for_each body are not supported"));
            if (body_definition.at("inputs").empty())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each body requires an item input"));
            const auto find_body_contract = [&](const Json &contracts, const std::string &contract_id,
                                                const std::string &where) -> const Json & {
                const auto found = std::find_if(contracts.begin(), contracts.end(),
                    [&](const Json &candidate) {
                        return candidate.is_object() && candidate.value("id", std::string{}) == contract_id;
                    });
                if (found == contracts.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message(where + " is missing " + contract_id));
                return *found;
            };
            const auto &item_input = find_body_contract(body_definition.at("inputs"), "item", "for_each body");
            const auto index_input = std::find_if(body_definition.at("inputs").begin(),
                body_definition.at("inputs").end(), [](const Json &input) {
                    return input.is_object() && input.value("id", std::string{}) == "index";
                });
            const auto key_input = std::find_if(body_definition.at("inputs").begin(),
                body_definition.at("inputs").end(), [](const Json &input) {
                    return input.is_object() && input.value("id", std::string{}) == "key";
                });
            std::set<std::string> input_ids;
            for (const auto &input : body_definition.at("inputs")) {
                const auto input_id = required_string(input, "id", "for_each body input");
                if (!input_ids.insert(input_id).second || input_id == "items")
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each body inputs must have unique ids; items is reserved"));
                schema_type(input.value("schema", Json::object()), "for_each input " + input_id);
            }
            if (schema_type(item_input.value("schema", Json::object()), "for_each item input") == "table" ||
                (index_input != body_definition.at("inputs").end() &&
                 schema_type(index_input->value("schema", Json::object()), "for_each index input") != "integer") ||
                (key_input != body_definition.at("inputs").end() &&
                 schema_type(key_input->value("schema", Json::object()), "for_each key input") != "string"))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each body item must be scalar/object; optional index/key inputs are integer/string"));
            std::set<std::string> output_ids;
            for (const auto &output : body_definition.at("outputs")) {
                const auto output_id = required_string(output, "id", "for_each body output");
                if (!output_ids.insert(output_id).second)
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each body outputs must have unique ids"));
                const auto output_type = normalized_base_schema_type(
                    output.value("schema", Json::object()), "for_each output " + output_id);
                static_cast<void>(output_type);
            }

            auto nested_stack = stack;
            nested_stack.push_back(key);
            const auto loop_path = (scope_path.empty() ? std::string{} : scope_path + "/") +
                "for_each:" + id + "/subgraph:" + subgraph_id + "@" + std::to_string(version);
            auto body = expand_scope(body_definition, loop_path, depth + 1, std::move(nested_stack),
                                     number_for(id) + ".");
            if (!body.conditional_runtime.empty() || !body.for_each_runtime.empty())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional and for_each calls nested in a for_each body are not supported"));
            if (body.operations.empty() || body.operations.size() > static_cast<std::size_t>(max_work_items))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + id + " body size " +
                                std::to_string(body.operations.size()) + " exceeds max_work_items=" +
                                std::to_string(max_work_items)));
            if (body.inputs.find("input:item") == body.inputs.end())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each body item input has no mapped operation target"));
            if ((index_input != body_definition.at("inputs").end() &&
                 body.inputs.find("input:index") == body.inputs.end()) ||
                (key_input != body_definition.at("inputs").end() &&
                 body.inputs.find("input:key") == body.inputs.end()))
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("declared for_each index/key inputs require a mapped operation target"));
            for (const auto &input : body_definition.at("inputs")) {
                const auto input_id = input.at("id").get<std::string>();
                if (body.inputs.find("input:" + input_id) == body.inputs.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each input " + input_id + " requires a mapped operation target"));
            }
            for (const auto &output : body_definition.at("outputs")) {
                const auto output_id = output.at("id").get<std::string>();
                const auto mapped = body.outputs.find("output:" + output_id);
                if (mapped == body.outputs.end() || mapped->second.size() != 1)
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each output " + output_id + " must map to one producer"));
            }
            const auto runtime_id = scope_path.empty() ? id : allocate_id(loop_path + "/call:" + id);
            const auto operation_id = loop_operation_id(runtime_id);
            operation_for_id_[runtime_id] = operation_id;
            const auto item_schema = item_input.at("schema");
            dynamic_port_schemas_[runtime_id + "\ninput:items"] =
                Json{{"type", "array"}, {"items", item_schema}};
            for (const auto &input : body_definition.at("inputs")) {
                const auto input_id = input.at("id").get<std::string>();
                if (input_id != "item" && input_id != "index" && input_id != "key")
                    dynamic_port_schemas_[runtime_id + "\ninput:" + input_id] = input.at("schema");
            }
            for (const auto &output : body_definition.at("outputs")) {
                const auto output_id = output.at("id").get<std::string>();
                const auto body_schema = output.at("schema");
                dynamic_port_schemas_[runtime_id + "\noutput:" + output_id] = body_schema;
            }
            local_loops.emplace(id, LocalLoop{id, runtime_id, key, subgraph_id, version,
                static_cast<std::size_t>(max_iterations), static_cast<std::size_t>(max_work_items),
                key_field, key_values, std::move(body)});
        }

        ExpandedScope result;
        for (auto &[_, operation] : local_operations)
            result.operations.push_back(std::move(operation));
        for (const auto &[_, branch] : local_branches) {
            WorkflowOperation placeholder;
            placeholder.id = branch.runtime_id;
            placeholder.operation = "streamfind.controls.if";
            placeholder.control = {{"if_call_id", branch.key}};
            result.operations.push_back(std::move(placeholder));
        }
        for (auto &[_, call] : local_calls) {
            const auto boundary = [&](const std::string &id, const std::string &phase) {
                WorkflowOperation operation;
                operation.id = id;
                operation.operation = "streamfind.internal.function_boundary";
                operation.scope_path = call.path + "/node:" + phase;
                operation.control = {{"function_boundary", phase}};
                result.operations.push_back(std::move(operation));
            };
            boundary(call.entry, "entry");
            boundary(call.exit, "exit");
            // Every root of the body follows entry. Completion waits for all
            // body nodes, including side effects and unselected branches.
            result.control_connections.push_back({{"source_operation", call.entry},
                {"source_port", "next"}, {"target_operation", call.exit}, {"target_port", "execution"}});
            result.execution_dependencies.push_back({call.entry, call.exit});
            for (const auto &operation : call.expanded.operations) {
                const bool has_control = std::any_of(call.expanded.control_connections.begin(),
                    call.expanded.control_connections.end(), [&](const Json &edge) {
                        return edge.value("target_operation", std::string{}) == operation.id;
                    });
                if (!has_control) {
                    result.control_connections.push_back({{"source_operation", call.entry},
                        {"source_port", "next"}, {"target_operation", operation.id}, {"target_port", "execution"}});
                    result.execution_dependencies.push_back({call.entry, operation.id});
                }
                result.execution_dependencies.push_back({operation.id, call.exit});
            }
            result.operations.insert(result.operations.end(), call.expanded.operations.begin(),
                                     call.expanded.operations.end());
            result.connections.insert(result.connections.end(), call.expanded.connections.begin(),
                                      call.expanded.connections.end());
            for (const auto &connection : call.expanded.control_connections)
                result.control_connections.push_back(connection);
            result.execution_dependencies.insert(result.execution_dependencies.end(),
                call.expanded.execution_dependencies.begin(), call.expanded.execution_dependencies.end());
            for (const auto &runtime : call.expanded.conditional_runtime)
                result.conditional_runtime.push_back(runtime);
            result.for_each_runtime.insert(result.for_each_runtime.end(),
                call.expanded.for_each_runtime.begin(), call.expanded.for_each_runtime.end());
        }
        for (auto &[_, loop] : local_loops) {
            WorkflowOperation placeholder;
            placeholder.id = loop.runtime_id;
            placeholder.operation = operation_for_id_.at(loop.runtime_id);
            placeholder.control = {{"for_each_call_id", loop.runtime_id}};
            result.operations.push_back(std::move(placeholder));

            WorkflowForEachRuntime runtime;
            runtime.id = loop.runtime_id;
            runtime.scope_path = (scope_path.empty() ? std::string{} : scope_path + "/") +
                "for_each:" + loop.id + "/subgraph:" + loop.subgraph_id + "@" + std::to_string(loop.version);
            runtime.operation = operation_for_id_.at(loop.runtime_id);
            runtime.subgraph_id = loop.subgraph_id;
            runtime.version = loop.version;
            runtime.max_iterations = loop.max_iterations;
            runtime.max_work_items = loop.max_work_items;
            runtime.key_field = loop.key_field;
            runtime.key_values = loop.key_values;
            runtime.operations = std::move(loop.body.operations);
            runtime.connections = std::move(loop.body.connections);
            runtime.control_connections = std::move(loop.body.control_connections);
            runtime.execution_dependencies = std::move(loop.body.execution_dependencies);
            const auto &definition = *definitions_.at(loop.definition).value;
            const auto item_input = std::find_if(definition.at("inputs").begin(),
                definition.at("inputs").end(), [](const Json &input) {
                    return input.is_object() && input.value("id", std::string{}) == "item";
                });
            runtime.input_schemas["items"] = Json{{"type", "array"},
                                                   {"items", item_input->at("schema")}};
            for (const auto &input : definition.at("inputs")) {
                const auto input_id = input.at("id").get<std::string>();
                Json targets = Json::array();
                for (const auto &endpoint : loop.body.inputs.at("input:" + input_id))
                    targets.push_back({{"operation_id", endpoint.operation_id},
                                       {"target_port", endpoint.port}});
                runtime.inputs[input_id] = std::move(targets);
                if (input_id != "item" && input_id != "index" && input_id != "key")
                    runtime.input_schemas[input_id] = input.at("schema");
            }
            for (const auto &output : definition.at("outputs")) {
                const auto output_id = output.at("id").get<std::string>();
                const auto endpoint = loop.body.outputs.at("output:" + output_id).front();
                const auto body_schema = output.at("schema");
                runtime.outputs[output_id] = {{"operation_id", endpoint.operation_id},
                                              {"source_port", endpoint.port},
                                              {"schema", body_schema}};
                for (const auto *field : {"pref_label", "definition"})
                    if (output.contains(field)) runtime.outputs[output_id][field] = output.at(field);
            }
            result.for_each_runtime.push_back(std::move(runtime));
        }
        if (result.operations.size() > kMaximumExpandedNodes)
            throw Error(ErrorCode::WorkflowValidation, fail_message("expanded operation count exceeds the limit"));

        std::set<std::string> connected_call_inputs;
        for (const auto &connection_value : graph.at("connections")) {
            const auto connection = WorkflowConnection::from_json(connection_value);
            if (!local_calls.contains(connection.target_operation) &&
                !local_loops.contains(connection.target_operation)) continue;
            const auto input_id = call_port(connection.target_port, "input", "call connection target port");
            connected_call_inputs.insert(connection.target_operation + "\n" + input_id);
        }
        if (graph.contains("inputs")) {
            if (!graph.at("inputs").is_array())
                throw Error(ErrorCode::WorkflowValidation, fail_message("definition inputs must be an array"));
            for (const auto &input : graph.at("inputs")) {
                if (!input.is_object() || !input.contains("targets") || !input.at("targets").is_array()) continue;
                for (const auto &target : input.at("targets")) {
                    if (!target.is_object() || !target.contains("operation_id") ||
                        !target.contains("target_port") || !target.at("target_port").is_string()) continue;
                    const auto id = numeric_id(target.at("operation_id"), "input target operation_id");
                    if (local_calls.contains(id))
                        connected_call_inputs.insert(id + "\n" +
                            call_port(target.at("target_port").get<std::string>(), "input",
                                      "subgraph input mapping target"));
                    else if (local_loops.contains(id))
                        connected_call_inputs.insert(id + "\n" +
                            call_port(target.at("target_port").get<std::string>(), "input",
                                      "for_each input mapping target"));
                }
            }
        }
        if (!(scope_path.empty() && allow_unbound_root_inputs_)) {
            for (const auto &[call_id, call] : local_calls) {
                const auto definition = definitions_.at(call.definition).value;
                for (const auto &input : definition->at("inputs")) {
                    const auto input_id = required_string(input, "id", "subgraph input");
                    if (!connected_call_inputs.contains(call_id + "\n" + input_id))
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("call " + call_id + " does not bind required input " + input_id));
                }
            }
            for (const auto &[call_id, loop] : local_loops) {
                if (!connected_call_inputs.contains(call_id + "\nitems"))
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each call " + call_id + " does not bind required input items"));
                const auto &definition = *definitions_.at(loop.definition).value;
                for (const auto &input : definition.at("inputs")) {
                    const auto input_id = input.at("id").get<std::string>();
                    if (input_id == "item" || input_id == "index" || input_id == "key") continue;
                    if (!connected_call_inputs.contains(call_id + "\n" + input_id))
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("for_each call " + call_id +
                                                 " does not bind capture input " + input_id));
                }
            }
        }

        const auto resolve_source = [&](const std::string &id, const std::string &port,
                                        const std::string &where) -> std::vector<Endpoint> {
            const auto operation = global_operation_ids.find(id);
            if (operation != global_operation_ids.end()) return {{operation->second, port}};
            const auto call = local_calls.find(id);
            if (call != local_calls.end()) {
                const auto output_id = call_port(port, "output", where + " source port");
                const auto endpoint = call->second.expanded.outputs.find("output:" + output_id);
                if (endpoint == call->second.expanded.outputs.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message(where + " references unknown subgraph output " + output_id));
                return endpoint->second;
            }
            const auto loop = local_loops.find(id);
            if (loop != local_loops.end()) {
                const auto output_id = call_port(port, "output", where + " source port");
                const auto &definition = *definitions_.at(loop->second.definition).value;
                const auto output = std::find_if(definition.at("outputs").begin(),
                    definition.at("outputs").end(), [&](const Json &candidate) {
                        return candidate.is_object() && candidate.value("id", std::string{}) == output_id;
                    });
                if (output == definition.at("outputs").end())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message(where + " references unknown for_each output " + output_id));
                return {{loop->second.runtime_id, output_id}};
            }
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references unknown node " + id));
        };
        const auto resolve_target = [&](const std::string &id, const std::string &port,
                                        const std::string &where) -> std::vector<Endpoint> {
            const auto operation = global_operation_ids.find(id);
            if (operation != global_operation_ids.end()) return {{operation->second, port}};
            const auto call = local_calls.find(id);
            if (call != local_calls.end()) {
                const auto input_id = call_port(port, "input", where + " target port");
                const auto endpoints = call->second.expanded.inputs.find("input:" + input_id);
                if (endpoints == call->second.expanded.inputs.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message(where + " references unknown subgraph input " + input_id));
                return endpoints->second;
            }
            const auto loop = local_loops.find(id);
            if (loop != local_loops.end()) {
                const auto input_id = call_port(port, "input", where + " target port");
                if (input_id == "items") return {{loop->second.runtime_id, "items"}};
                const auto &definition = *definitions_.at(loop->second.definition).value;
                const auto input = std::find_if(definition.at("inputs").begin(),
                    definition.at("inputs").end(), [&](const Json &candidate) {
                        return candidate.is_object() && candidate.value("id", std::string{}) == input_id;
                    });
                if (input == definition.at("inputs").end() || input_id == "item" ||
                    input_id == "index" || input_id == "key")
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message(where + " references unknown for_each input " + input_id));
                return {{loop->second.runtime_id, input_id}};
            }
            throw Error(ErrorCode::WorkflowValidation,
                        fail_message(where + " references unknown node " + id));
        };

        for (const auto &[loop_id, loop] : local_loops) {
            const auto item_connections = std::count_if(graph.at("connections").begin(),
                graph.at("connections").end(), [&](const Json &value) {
                    if (!value.is_object() || !value.contains("target_operation") ||
                        numeric_id(value.at("target_operation"), "for_each target_operation") != loop_id)
                        return false;
                    return value.value("target_port", std::string{}) == "input:items";
                });
            if (item_connections != 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each call " + loop_id + " requires exactly one items connection"));
            const auto connection = std::find_if(graph.at("connections").begin(),
                graph.at("connections").end(), [&](const Json &value) {
                    return value.is_object() &&
                           value.contains("target_operation") &&
                           numeric_id(value.at("target_operation"), "for_each target_operation") == loop_id &&
                           value.value("target_port", std::string{}) == "input:items";
                });
            const auto source = resolve_source(
                numeric_id(connection->at("source_operation"), "for_each items source_operation"),
                required_string(*connection, "source_port", "for_each items connection"),
                "for_each items connection");
            if (source.size() != 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("for_each items must resolve to one non-conditional array output"));
            if (registry_) {
                const auto source_schema = output_schema(source.front(), "for_each items connection");
                if (schema_type(source_schema, "for_each items source") != "array" ||
                    !source_schema.contains("items") || !source_schema.at("items").is_object())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each items source must declare a typed array schema"));
                const auto &definition = *definitions_.at(loop.definition).value;
                const auto item_input = std::find_if(definition.at("inputs").begin(),
                    definition.at("inputs").end(), [](const Json &input) {
                        return input.is_object() && input.value("id", std::string{}) == "item";
                    });
                if (item_input == definition.at("inputs").end() ||
                    (item_input->at("schema").value("type", std::string{}) != "json" &&
                     source_schema.at("items").value("type", std::string{}) !=
                        item_input->at("schema").value("type", std::string{})))
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("for_each item schema does not match its array element schema"));
            }
        }

        for (auto &[_, branch] : local_branches) {
            const auto condition_call = local_calls.find(branch.condition_operation);
            const auto condition_endpoints = resolve_source(branch.condition_operation,
                                                             branch.condition_port,
                                                             "conditional call condition");
            if (condition_endpoints.size() != 1)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call " + branch.id +
                                         " condition must be a single value outside a branch"));
            const auto &condition = condition_endpoints.front();
            const auto condition_type = actual_type(condition, true,
                                                    "conditional call " + branch.id + " condition");
            if (!condition_type.empty() && condition_type != "boolean")
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("conditional call " + branch.id +
                                         " condition must have Boolean type"));
            branch.condition_operation = condition.operation_id;
            branch.condition_port = condition.port;
            result.conditional_runtime.push_back({
                {"id", branch.key},
                {"operation_id", branch.runtime_id},
                {"condition_operation", branch.condition_operation},
                {"condition_port", branch.condition_port}});
            result.execution_dependencies.push_back(
                {branch.condition_operation, branch.runtime_id});
            if (condition_call != local_calls.end())
                result.execution_dependencies.push_back({condition_call->second.exit, branch.runtime_id});
        }

        std::set<std::string> execution_targets;
        for (const auto &item : control_connections) {
            allowed_fields(item, {"source_operation", "source_port", "target_operation", "target_port"},
                           "control connection");
            if (!item.contains("source_operation") || !item.contains("source_port") ||
                !item.contains("target_operation") || !item.contains("target_port") ||
                !item.at("source_port").is_string() || !item.at("target_port").is_string())
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("control connection requires source/target operation IDs and ports"));
            const auto source_local_id = numeric_id(item.at("source_operation"),
                                                    "control connection source_operation");
            const auto target_local_id = numeric_id(item.at("target_operation"),
                                                    "control connection target_operation");
            const auto source_port = item.at("source_port").get<std::string>();
            const auto target_port = item.at("target_port").get<std::string>();
            if (target_port != "execution")
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("control connection target_port must be execution"));
            if (!execution_targets.insert(target_local_id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("an operation execution input accepts only one incoming control connection"));

            std::string source_id;
            std::string source_dependency;
            if (const auto operation = global_operation_ids.find(source_local_id);
                operation != global_operation_ids.end()) {
                if (source_port != "next")
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("operation control outputs use source_port next"));
                source_id = operation->second;
                if (registry_) {
                    const auto *definition = registry_->find(operation_for_id_.at(source_id));
                    if (!definition || std::none_of(definition->definition().execution_outputs.begin(),
                            definition->definition().execution_outputs.end(), [](const auto &port) {
                                return port.id == "next";
                            }))
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("operation has no Next execution output: " + source_local_id));
                }
                source_dependency = operation->second;
            } else if (const auto branch = local_branches.find(source_local_id);
                       branch != local_branches.end()) {
                if (source_port != "true" && source_port != "false")
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("If control outputs use source_port true or false"));
                source_id = branch->second.runtime_id;
                source_dependency = branch->second.runtime_id;
            } else if (const auto loop = local_loops.find(source_local_id);
                       loop != local_loops.end()) {
                if (source_port != "next")
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("For each control outputs use source_port next"));
                source_id = loop->second.runtime_id;
                source_dependency = loop->second.runtime_id;
            } else if (const auto call = local_calls.find(source_local_id); call != local_calls.end()) {
                if (source_port != "next")
                    throw Error(ErrorCode::WorkflowValidation, fail_message("function control output must be next"));
                source_id = call->second.exit;
                source_dependency = source_id;
            } else {
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("control connection references unknown source node " + source_local_id));
            }

            std::string target_id;
            std::string target_dependency;
            if (const auto operation = global_operation_ids.find(target_local_id);
                operation != global_operation_ids.end()) {
                target_id = operation->second;
                if (registry_) {
                    const auto *definition = registry_->find(operation_for_id_.at(target_id));
                    if (!definition || std::none_of(definition->definition().execution_inputs.begin(),
                            definition->definition().execution_inputs.end(), [](const auto &port) {
                                return port.id == "execution";
                            }))
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("operation has no Execute input: " + target_local_id));
                }
                target_dependency = operation->second;
            } else if (const auto branch = local_branches.find(target_local_id);
                       branch != local_branches.end()) {
                target_id = branch->second.runtime_id;
                target_dependency = branch->second.runtime_id;
            } else if (const auto loop = local_loops.find(target_local_id);
                       loop != local_loops.end()) {
                target_id = loop->second.runtime_id;
                target_dependency = loop->second.runtime_id;
            } else if (const auto call = local_calls.find(target_local_id); call != local_calls.end()) {
                target_id = call->second.entry;
                target_dependency = target_id;
            } else {
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("control connection references unknown target node " + target_local_id));
            }
            if (source_id == target_id || source_dependency == target_dependency)
                throw Error(ErrorCode::WorkflowValidation,
                            fail_message("control connection cannot connect a node to itself"));
            result.control_connections.push_back({{"source_operation", source_id},
                                                  {"source_port", source_port},
                                                  {"target_operation", target_id},
                                                  {"target_port", target_port}});
            result.execution_dependencies.push_back({source_dependency, target_dependency});
        }

        for (const auto &item : graph.at("connections")) {
            const auto connection = WorkflowConnection::from_json(item);
            const auto sources = resolve_source(connection.source_operation, connection.source_port,
                                                "connection source");
            const auto targets = resolve_target(connection.target_operation, connection.target_port,
                                                "connection target");
            for (const auto &source : sources)
                for (const auto &target : targets) {
                    result.connections.push_back({source.operation_id, source.port,
                                                  target.operation_id, target.port});
                    if (const auto call = local_calls.find(connection.source_operation); call != local_calls.end())
                        result.execution_dependencies.push_back({call->second.exit, target.operation_id});
                }
        }

        if (graph.contains("inputs")) {
            if (!graph.at("inputs").is_array())
                throw Error(ErrorCode::WorkflowValidation, fail_message("definition inputs must be an array"));
            std::set<std::string> names;
            for (const auto &input : graph.at("inputs")) {
                allowed_fields(input, {"id", "schema", "pref_label", "definition", "targets"}, "subgraph input");
                const auto id = required_string(input, "id", "subgraph input");
                if (!names.insert(id).second)
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("duplicate input id " + id));
                if (input.contains("pref_label") &&
                    (!input.at("pref_label").is_string() || input.at("pref_label").get<std::string>().empty()))
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("input " + id + " pref_label must be a non-empty string"));
                if (input.contains("definition") && !input.at("definition").is_string())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("input " + id + " definition must be a string"));
                if (!input.contains("schema") || !input.contains("targets") ||
                    !input.at("targets").is_array())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("input " + id + " requires a schema and a target list"));
                static_cast<void>(schema_type(input.at("schema"), "input " + id));
                auto &mapped = result.inputs["input:" + id];
                for (const auto &target_value : input.at("targets")) {
                    allowed_fields(target_value, {"operation_id", "target_port"}, "input target");
                    if (!target_value.contains("operation_id"))
                        throw Error(ErrorCode::WorkflowValidation,
                                    fail_message("input target requires operation_id"));
                    const auto target_id = numeric_id(target_value.at("operation_id"), "input target operation_id");
                    const auto target_port = required_string(target_value, "target_port", "input target");
                    auto endpoints = resolve_target(target_id, target_port, "input " + id);
                    for (const auto &endpoint : endpoints) {
                        check_declared_type(input.at("schema"), endpoint, false, "input " + id);
                        if (endpoint.port.rfind("parameter:", 0) == 0) {
                            const auto operation = std::find_if(result.operations.begin(), result.operations.end(),
                                [&](const WorkflowOperation &candidate) {
                                    return candidate.id == endpoint.operation_id;
                                });
                            if (operation != result.operations.end()) {
                                auto &bindings = operation->inputs["$streamfind_boundary_parameters"];
                                if (!bindings.is_array()) bindings = Json::array();
                                const auto parameter_name = endpoint.port.substr(std::string("parameter:").size());
                                if (std::find(bindings.begin(), bindings.end(), Json(parameter_name)) == bindings.end())
                                    bindings.push_back(parameter_name);
                            }
                        }
                        mapped.push_back(endpoint);
                    }
                }
            }
        }

        if (graph.contains("outputs")) {
            if (!graph.at("outputs").is_array())
                throw Error(ErrorCode::WorkflowValidation, fail_message("definition outputs must be an array"));
            std::set<std::string> names;
            for (const auto &output : graph.at("outputs")) {
                allowed_fields(output, {"id", "schema", "source_operation", "source_port",
                                         "pref_label", "definition"}, "subgraph output");
                const auto id = required_string(output, "id", "subgraph output");
                if (!names.insert(id).second)
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("duplicate output id " + id));
                if (!output.contains("schema") || !output.contains("source_operation"))
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("output " + id + " requires a schema and source operation"));
                if (output.contains("pref_label") &&
                    (!output.at("pref_label").is_string() || output.at("pref_label").get<std::string>().empty()))
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("output " + id + " pref_label must be a non-empty string"));
                if (output.contains("definition") && !output.at("definition").is_string())
                    throw Error(ErrorCode::WorkflowValidation,
                                fail_message("output " + id + " definition must be a string"));
                const auto source_id = numeric_id(output.at("source_operation"), "output source_operation");
                const auto source_port = required_string(output, "source_port", "output " + id);
                const auto endpoints = resolve_source(source_id, source_port, "output " + id);
                for (const auto &endpoint : endpoints)
                    check_declared_type(output.at("schema"), endpoint, true, "output " + id);
                result.outputs.emplace("output:" + id, endpoints);
            }
        }
        return result;
    }

    const OperationRegistry *registry_{nullptr};
    bool allow_unbound_root_inputs_{false};
    std::map<std::string, Definition> definitions_;
    std::unordered_set<std::string> used_ids_;
    std::map<std::string, std::string> operation_for_id_;
    std::map<std::string, Json> dynamic_port_schemas_;
};

} // namespace streamfind::workflow_subgraph_detail

namespace streamfind {

Workflow Workflow::expand_subgraphs(const OperationRegistry *registry,
                                    bool allow_unbound_root_inputs) const {
    return workflow_subgraph_detail::Expander(*this, registry, allow_unbound_root_inputs).expand(*this);
}

} // namespace streamfind
