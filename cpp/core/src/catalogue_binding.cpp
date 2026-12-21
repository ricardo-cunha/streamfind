#include "streamfind/catalogue_binding.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/project_table_store.hpp"

#include <stdexcept>

namespace streamfind::catalogue {
namespace {

ParameterDefinition parameter_definition(const Json &item) {
    ParameterDefinition parameter;
    parameter.name = item.at("name").get<std::string>();
    parameter.description = item.value("description", item.value("definition", ""));
    auto schema = item.at("schema");
    const auto semantic_contract = schema.value("x-streamfind-semantic-contract", "");
    if (schema.value("type", "") == "table")
    {
        parameter.table_input_schema = schema;
        const auto properties = schema.value("properties", Json::object());
        if (!properties.empty()) {
            Json columns = Json::array();
            for (const auto &[name, property] : properties.items()) {
                const auto &column = property.at("items");
                auto type = column.value("type", "string");
                if (type == "number") type = "real";
                columns.push_back({{"name", name}, {"type", type}, {"required", false}});
            }
            schema["columns"] = std::move(columns);
        }
    }
    parameter.type = TypeDescriptor::from_json(schema);
    parameter.required = item.value("required", false);
    parameter.default_value = item.value("default", Json(nullptr));
    parameter.example = item.value("example", Json(nullptr));
    parameter.constraints = item.value("constraints", Json::object());
    parameter.semantic_contract = item.value("semantic_contract", semantic_contract);
    parameter.output_context_kind = item.value("output_context_kind", "");
    parameter.output_context_port = item.value("output_context_port", "");
    return parameter;
}

ParameterSchema parameter_schema(const Json &entry) {
    ParameterSchema schema;
    for (const auto &item : entry.value("parameters", Json::array()))
        schema.definitions.push_back(parameter_definition(item));
    return schema;
}


Json shape_table_result(Json result, const Json &schema) {
    if (schema.value("type", "") != "table") return result;
    Json columns = Json::object();
    const auto properties = schema.value("properties", Json::object());
    for (auto it = properties.begin(); it != properties.end(); ++it)
        columns[it.key()] = Json::array();
    for (const auto &row : result)
        for (auto it = columns.begin(); it != columns.end(); ++it)
            it.value().push_back(row.contains(it.key()) ? row.at(it.key()) : Json(nullptr));
    return {{"row_count", result.size()}, {"columns", std::move(columns)}};
}

}  // namespace

MethodDefinition method_definition(const Json &entry) {
    MethodDefinition definition;
    definition.id = entry.at("canonical_id").get<std::string>();
    definition.name = entry.value("label", definition.id);
    definition.description = entry.value("definition", entry.value("label", ""));
    definition.plugin = entry.value("plugin", "");
    definition.reads = entry.value("effects", Json::object()).value("reads", std::vector<std::string>{});
    definition.writes = entry.value("effects", Json::object()).value("writes", std::vector<std::string>{});
    for (const auto &item : entry.value("effects", Json::object()).value("conditional_reads", Json::array()))
        definition.conditional_reads.push_back({item.at("table").get<std::string>(), item.at("parameter").get<std::string>(), item.value("equals", Json())});
    definition.single_occurrence = entry.value("single_occurrence", false);
    definition.parameters = parameter_schema(entry);
    return definition;
}

OperationDefinition operation_definition(const Json &entry) {
    OperationDefinition definition;
    definition.id = entry.at("canonical_id").get<std::string>();
    definition.name = entry.value("label", definition.id);
    definition.description = entry.value("definition", entry.value("label", ""));
    definition.plugin = entry.value("plugin", "");
    definition.version = entry.value("operation_version", "1");
    definition.operation_role = entry.value("operation_role", "");
    definition.operation_class = entry.value("operation_class", "");
    definition.variable_action = entry.value("variable_action", "");
    definition.inherit_input_context = entry.value("inherit_input_context", false);
    definition.cacheable = entry.value("cacheable", true);
    definition.execution_effect = entry.value("execution_effect", "unspecified");
    definition.retry_safety = entry.value("retry_safety", "unspecified");
    definition.project_entry = entry.value("project_entry", false);
    definition.parameters = parameter_schema(entry);
    for (const auto &port : entry.value("input_ports", Json::array())) {
        auto parsed = OperationDefinition::Port::from_json(port);
        (parsed.schema.value("type", "") == "execution" ? definition.execution_inputs : definition.input_ports)
            .push_back(std::move(parsed));
    }
    for (const auto &port : entry.value("output_ports", Json::array())) {
        auto parsed = OperationDefinition::Port::from_json(port);
        (parsed.schema.value("type", "") == "execution" ? definition.execution_outputs : definition.output_ports)
            .push_back(std::move(parsed));
    }
    if (definition.project_entry && !definition.input_ports.empty())
        throw std::invalid_argument("catalogue: project-entry operation has input ports: " + definition.id);
    return definition;
}


void register_module(const PluginModuleBinding &module,
                     const Json &entries,
                     MethodRegistry &method_registry,
                     OperationRegistry &operation_registry) {
    for (const auto &dependency : module.required_modules) {
        const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto &entry) {
            return entry.value("module_id", "") == dependency;
        });
        if (found == entries.end())
            throw std::invalid_argument("catalogue: missing module dependency " + dependency +
                                        " for module " + module.module_id);
    }
    if (!module.database_tables.empty()) {
        const auto manifest = project_database_table_manifest_json(module.plugin_id, module.module_id);
        if (!manifest)
            throw std::invalid_argument("catalogue: table manifest unavailable for module " +
                                        module.module_id);
        for (const auto &table : module.database_tables) {
            const auto found = std::find_if(manifest->begin(), manifest->end(), [&](const auto &entry) {
                return entry.value("name", "") == table;
            });
            if (found == manifest->end())
                throw std::invalid_argument("catalogue: missing owned table " + table +
                                            " for module " + module.module_id);
        }
    }
    for (const auto &binding : module.methods) {
        bool found = false;
        for (const auto &entry : entries) {
            if (entry.value("kind", "") == "method" &&
                entry.value("canonical_id", "") == binding.id &&
                entry.value("plugin", "") == module.plugin_id &&
                entry.value("module_id", "") == module.module_id) {
                method_registry.register_method(
                    Method(method_definition(entry), binding.executor, binding.validator,
                           binding.context_executor));
                found = true;
                break;
            }
        }
        if (!found) throw std::invalid_argument("catalogue: invalid method binding " + std::string(binding.id) + " for module " + module.module_id);
    }
    for (const auto &binding : module.operations) {
        bool found = false;
        for (const auto &entry : entries) {
            if (entry.value("kind", "") == "operation" &&
                entry.value("canonical_id", "") == binding.id &&
                entry.value("plugin", "") == module.plugin_id &&
                entry.value("module_id", "") == module.module_id) {
                const auto result_schema = entry.value("result", Json::object()).value("schema", Json::object());
                const auto executor = binding.executor;
                auto shaped_executor = [executor, result_schema](
                    OperationExecutionContext &context, const Json &parameters,
                    const std::string &operation_instance, const Json &inputs) {
                    return shape_table_result(
                        executor(context, parameters, operation_instance, inputs), result_schema);
                };
                operation_registry.register_operation(
                    Operation(operation_definition(entry), std::move(shaped_executor), binding.validator));
                found = true;
                break;
            }
        }
        if (!found) throw std::invalid_argument("catalogue: invalid operation binding " + std::string(binding.id) + " for module " + module.module_id);
    }
}


void register_module(const PluginModuleBinding &module,
                     const Json &entries,
                     MethodRegistry &method_registry) {
    OperationRegistry operations;
    register_module(module, entries, method_registry, operations);
}

void register_module(const PluginModuleBinding &module,
                     const Json &entries,
                     OperationRegistry &operation_registry) {
    MethodRegistry methods;
    register_module(module, entries, methods, operation_registry);
}

void install_module_schema(const PluginModuleBinding &module, Project &project) {
    if (module.schema_version < 1)
        throw std::invalid_argument("catalogue: invalid schema version for module " + module.module_id);
    if (!module.database_tables.empty()) {
        const auto manifest = project_database_table_manifest_json(module.plugin_id, module.module_id);
        if (!manifest)
            throw std::invalid_argument("catalogue: table manifest unavailable for module " + module.module_id);
        for (const auto &table : module.database_tables) {
            const auto found = std::find_if(manifest->begin(), manifest->end(), [&](const auto &entry) {
                return entry.value("name", "") == table;
            });
            if (found == manifest->end())
                throw std::invalid_argument("catalogue: missing owned table " + table +
                                            " for module " + module.module_id);
        }
    }

    ProjectTableStore::transaction(project, module.database_tables, [&](ProjectTableStore &tables) {
        tables.execute(
            "CREATE TABLE IF NOT EXISTS MODULE_SCHEMA (plugin_id VARCHAR NOT NULL, module_id VARCHAR NOT NULL, "
            "schema_version INTEGER NOT NULL, installed_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
            "PRIMARY KEY (plugin_id, module_id))");
        const auto installed_value = tables.scalar("SELECT schema_version FROM MODULE_SCHEMA WHERE plugin_id = '" +
                                                   module.plugin_id + "' AND module_id = '" + module.module_id + "' LIMIT 1");
        const int installed_version = installed_value ? std::stoi(*installed_value) : 0;
        if (installed_version > module.schema_version)
            throw std::invalid_argument("catalogue: schema downgrade for module " + module.module_id);
        if (installed_version == 0) {
            if (module.schema_binding) module.schema_binding(tables);
        } else if (installed_version < module.schema_version) {
            if (!module.schema_migration)
                throw std::invalid_argument("catalogue: migration unavailable for module " + module.module_id);
            module.schema_migration(tables, installed_version);
        }
        for (const auto &table : module.database_tables)
            if (!tables.has_table(table))
                throw Error(ErrorCode::SchemaMismatch, "schema installer did not create module table: " + table);

        const auto quote = [](const std::string &value) {
            std::string escaped;
            escaped.reserve(value.size() + 2);
            for (const char ch : value) {
                escaped += ch;
                if (ch == '\'') escaped += '\'';
            }
            return "'" + escaped + "'";
        };
        tables.execute("DELETE FROM MODULE_SCHEMA WHERE plugin_id = " + quote(module.plugin_id) +
                       " AND module_id = " + quote(module.module_id));
        tables.execute("INSERT INTO MODULE_SCHEMA (plugin_id, module_id, schema_version) VALUES (" +
                       quote(module.plugin_id) + ", " + quote(module.module_id) + ", " +
                       std::to_string(module.schema_version) + ")");
    });
}

}  // namespace streamfind::catalogue
