#include <filesystem>
#include <iostream>
#include <stdexcept>

#include "streamfind/catalogue.hpp"
#include "streamfind/project.hpp"
#include "streamfind/project_table_store.hpp"
#include "../support/tmp_projects.hpp"

int main() {
    try {
    const auto path = streamfind::test::tmp_projects_dir() / "dynamic_schema_install_test.duckdb";
    std::filesystem::create_directories(path.parent_path());
    std::error_code error;
    std::filesystem::remove(path, error);

    streamfind::catalogue::set_runtime_document({
        {"version", 2},
        {"entries", streamfind::Json::array()},
        {"project_database_tables", streamfind::Json::array({streamfind::Json{
            {"resource_id", "https://streamfind.dev/catalogue/plugins/test#dynamicSchemaTable"},
            {"plugin", "test"},
            {"module_id", "test.module"},
            {"engine", "duckdb"},
            {"name", "DYNAMIC_SCHEMA_TABLE"},
            {"columns", streamfind::Json::array({
                streamfind::Json{{"name", "name"}, {"type", "string"}, {"database_type", "VARCHAR"}},
                streamfind::Json{{"name", "count"}, {"type", "integer"}, {"database_type", "INTEGER"}},
                streamfind::Json{{"name", "ratio"}, {"type", "real"}, {"database_type", "DOUBLE"}},
                streamfind::Json{{"name", "created"}, {"type", "timestamp"}, {"database_type", "TIMESTAMP"}},
                streamfind::Json{{"name", "amount"}, {"type", "decimal"}, {"database_type", "DECIMAL(18,3)"}},
                streamfind::Json{{"name", "payload"}, {"type", "binary"}, {"database_type", "BLOB"}},
                streamfind::Json{{"name", "tags"}, {"type", "array"}, {"database_type", "JSON"}},
                streamfind::Json{{"name", "metadata"}, {"type", "json"}, {"database_type", "JSON"}},
            })}}, streamfind::Json{
            {"resource_id", "https://streamfind.dev/catalogue/plugins/test#otherModuleTable"},
            {"plugin", "test"},
            {"module_id", "test.other"},
            {"engine", "duckdb"},
            {"name", "OTHER_MODULE_TABLE"},
            {"columns", streamfind::Json::array({
                streamfind::Json{{"name", "value"}, {"type", "string"}, {"database_type", "VARCHAR"}},
            })}}
        })},
        {"tables", streamfind::Json::array({streamfind::Json{
            {"table_contract_name", "TEST_RESULT_TABLE"},
            {"plugin", "test"},
            {"module_id", "test.module"},
            {"columns", streamfind::Json::array({
                streamfind::Json{{"name", "name"}, {"type", "string"}},
                streamfind::Json{{"name", "count"}, {"type", "integer"}},
                streamfind::Json{{"name", "ratio"}, {"type", "real"}},
                streamfind::Json{{"name", "created"}, {"type", "timestamp"}},
                streamfind::Json{{"name", "amount"}, {"type", "decimal"}},
                streamfind::Json{{"name", "payload"}, {"type", "binary"}},
                streamfind::Json{{"name", "tags"}, {"type", "array"}},
                streamfind::Json{{"name", "metadata"}, {"type", "json"}},
            })}}, streamfind::Json{
            {"table_contract_name", "TEST_SCHEMALESS_RESULT_TABLE"},
            {"plugin", "test"},
            {"module_id", "test.module"},
            {"columns", streamfind::Json::array()}
        }})}
    });

    streamfind::ProjectOptions options;
    options.database_path = path;

    auto project = streamfind::Project::create(options);
    streamfind::ProjectTableStore::install_database_manifest_schema(project, "test", "test.module");

    streamfind::ProjectTableStore tables(project);
    if (!tables.has_table("DYNAMIC_SCHEMA_TABLE"))
        throw std::runtime_error("declared project database table was not installed");
    if (tables.has_table("OTHER_MODULE_TABLE"))
        throw std::runtime_error("database table from another module was installed");
    if (tables.has_table("TEST_RESULT_TABLE") || tables.has_table("TEST_SCHEMALESS_RESULT_TABLE"))
        throw std::runtime_error("workflow result table was materialized in project DuckDB");
    const auto state = project.query_json(
        "SELECT schema_version FROM MODULE_SCHEMA WHERE plugin_id = 'test' AND module_id = 'test.module'");
    if (state.size() != 1 || state.at(0).value("schema_version", std::string{}) != "1")
        throw std::runtime_error("manifest schema state was not persisted");

    streamfind::ProjectTableStore::transaction(project, {"DYNAMIC_SCHEMA_TABLE"},
        [](streamfind::ProjectTableStore &tables) {
            tables.append("DYNAMIC_SCHEMA_TABLE",
                          {"name", "count", "ratio", "created", "amount", "payload", "tags", "metadata"},
                          {{std::string("native"), std::string("7"), std::string("1.25"),
                            std::string("2026-09-12 19:45:01.123456"), std::string("123456789012345.678"),
                            std::string({'A', '\0', 'B'}), std::string("[\"a\",\"b\"]"),
                            std::string("{\"source\":\"native\",\"ok\":true}")},
                           {std::string("nullable"), std::string("8"), std::string("2.5"),
                            std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt}});
        });
    const auto values = project.query_json(
        "SELECT name, CAST(created AS VARCHAR) AS created, CAST(amount AS VARCHAR) AS amount, "
        "octet_length(payload) AS payload_size, hex(payload) AS payload_hex, CAST(tags AS VARCHAR) AS tags, "
        "CAST(metadata AS VARCHAR) AS metadata "
        "FROM DYNAMIC_SCHEMA_TABLE ORDER BY count");
    if (values.size() != 2 || values.at(0).value("created", "") != "2026-09-12 19:45:01.123456" ||
        values.at(0).value("amount", "") != "123456789012345.678" ||
        values.at(0).value("payload_size", "") != "3" || values.at(0).value("payload_hex", "") != "410042" ||
        values.at(0).value("tags", "") != "[\"a\",\"b\"]" ||
        values.at(0).value("metadata", "") != "{\"source\":\"native\",\"ok\":true}")
        throw std::runtime_error("native timestamp, decimal, or blob append failed");
    return 0;
    } catch (const std::exception &error) {
        std::cerr << "failure: " << error.what() << '\n';
        return 3;
    }
}
