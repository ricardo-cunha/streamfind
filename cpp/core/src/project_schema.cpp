#include "project_schema.hpp"

#include "streamfind/project.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace streamfind::detail {
namespace project_schema_detail {

std::string error_text(duckdb_result &result) {
    const char *message = duckdb_result_error(&result);
    return message ? message : "DuckDB operation failed";
}

bool has_entry(duckdb_connection connection, const std::string &sql, const char *name,
               const char *kind) {
    duckdb_prepared_statement statement = nullptr;
    if (duckdb_prepare(connection, sql.c_str(), &statement) == DuckDBError) {
        const std::string message = statement ? duckdb_prepare_error(statement) : "DuckDB prepare failed";
        if (statement) duckdb_destroy_prepare(&statement);
        throw Error(ErrorCode::DatabaseError, std::string("inspect project ") + kind + ": " + message);
    }
    duckdb_bind_varchar(statement, 1, name);
    duckdb_result result{};
    if (duckdb_execute_prepared(statement, &result) == DuckDBError) {
        const auto message = error_text(result);
        duckdb_destroy_result(&result);
        duckdb_destroy_prepare(&statement);
        throw Error(ErrorCode::DatabaseError, std::string("inspect project ") + kind + ": " + message);
    }
    const bool exists = duckdb_row_count(&result) != 0;
    duckdb_destroy_result(&result);
    duckdb_destroy_prepare(&statement);
    return exists;
}

bool has_table(duckdb_connection connection, const char *table) {
    return has_entry(connection,
        "SELECT 1 FROM information_schema.tables WHERE table_schema = 'main' AND table_name = ? LIMIT 1",
        table, "tables");
}

bool has_column(duckdb_connection connection, const char *table, const char *column) {
    duckdb_prepared_statement statement = nullptr;
    const std::string sql =
        "SELECT 1 FROM information_schema.columns WHERE table_name = ? AND column_name = ? LIMIT 1";
    if (duckdb_prepare(connection, sql.c_str(), &statement) == DuckDBError) {
        const std::string message = statement ? duckdb_prepare_error(statement) : "DuckDB prepare failed";
        if (statement) duckdb_destroy_prepare(&statement);
        throw Error(ErrorCode::DatabaseError, "inspect project columns: " + message);
    }
    duckdb_bind_varchar(statement, 1, table);
    duckdb_bind_varchar(statement, 2, column);
    duckdb_result result{};
    if (duckdb_execute_prepared(statement, &result) == DuckDBError) {
        const auto message = error_text(result);
        duckdb_destroy_result(&result);
        duckdb_destroy_prepare(&statement);
        throw Error(ErrorCode::DatabaseError, "inspect project columns: " + message);
    }
    const bool exists = duckdb_row_count(&result) != 0;
    duckdb_destroy_result(&result);
    duckdb_destroy_prepare(&statement);
    return exists;
}

std::optional<int> schema_version(duckdb_connection connection) {
    duckdb_result result{};
    if (duckdb_query(connection, "SELECT schema_version FROM PROJECT LIMIT 1", &result) == DuckDBError) {
        const auto message = error_text(result);
        duckdb_destroy_result(&result);
        throw Error(ErrorCode::DatabaseError, "read project schema version: " + message);
    }
    if (!duckdb_row_count(&result)) {
        duckdb_destroy_result(&result);
        return std::nullopt;
    }
    const int version = duckdb_value_int32(&result, 0, 0);
    duckdb_destroy_result(&result);
    return version;
}

void require_columns(duckdb_connection connection,
                     const std::vector<std::pair<std::string, std::vector<std::string>>> &required) {
    for (const auto &[table, columns] : required) {
        if (!has_table(connection, table.c_str()))
            throw Error(ErrorCode::SchemaMismatch,
                "streamfind project schema is incomplete: table " + table + " is missing; the file was not modified");
        for (const auto &column : columns) {
            if (!has_column(connection, table.c_str(), column.c_str()))
                throw Error(ErrorCode::SchemaMismatch,
                    "streamfind project schema is incomplete: column " + table + "." + column +
                    " is missing; the file was not modified");
        }
    }
}

} // namespace project_schema_detail

void validate_project_schema(duckdb_connection connection, bool require_scheduler_tables) {
    using namespace project_schema_detail;
    if (!has_table(connection, "PROJECT"))
        throw Error(ErrorCode::SchemaMismatch,
            "DuckDB file is not a streamfind project: PROJECT table is missing; the file was not modified");
    const auto version = schema_version(connection);
    if (!version)
        throw Error(ErrorCode::SchemaMismatch, "streamfind project has no PROJECT row; the file was not modified");
    if (*version != kCurrentProjectSchemaVersion)
        throw Error(ErrorCode::SchemaMismatch,
            "unsupported streamfind project schema version " + std::to_string(*version) +
            " (expected " + std::to_string(kCurrentProjectSchemaVersion) + ")");

    std::vector<std::pair<std::string, std::vector<std::string>>> required = {
        {"PROJECT", {"workflow", "schema_version", "framework_version", "created_at", "result_store_id"}},
        {"AUDIT_TRAIL", {"operation_type", "object_type", "operation_details", "created_at"}},
        {"WORKFLOW_REVISION", {"revision", "workflow", "created_at"}},
        {"WORKFLOW_EXECUTION", {"workflow_revision", "launch_snapshot", "status", "progress",
            "result_reference", "started_at", "completed_at", "error", "created_at", "updated_at"}},
        {"WORKFLOW_EXECUTION_STEP", {"workflow_revision", "step_index", "operation", "parameters",
            "parameter_hash", "cache_key", "status", "progress", "result_reference", "error_code",
            "error_message", "started_at", "completed_at", "updated_at"}},
        {"RESULT_REGISTRY", {"result_id", "contract_id", "representation", "payload",
            "producer_operation", "producer_instance", "workflow_revision", "status", "created_at"}},
        {"RESULT_LINEAGE", {"result_id", "source_result_id", "source_port_id", "target_port_id"}},
        {"RESULT_CACHE", {"fingerprint", "operation_id", "status", "created_at", "last_used_at"}},
        {"RESULT_CACHE_OUTPUT", {"fingerprint", "output_port_id", "ordinal", "result_id"}},
    };
    if (require_scheduler_tables) {
        required.emplace_back("PROJECT_CONFIGURATION", std::vector<std::string>{
            "singleton", "configuration_schema_version", "configuration_revision", "settings"});
        required.emplace_back("PROJECT_SCHEDULE_STATE", std::vector<std::string>{
            "schedule_id", "generation", "definition", "lifecycle", "interval_anchor", "next_due",
            "retry_count", "active_occurrence_id", "last_diagnostic", "updated_at"});
        required.emplace_back("PROJECT_SCHEDULE_OCCURRENCE", std::vector<std::string>{
            "schedule_id", "generation", "occurrence_key", "due_at", "status", "attempt",
            "active_launch_id", "created_at", "updated_at"});
        required.emplace_back("PROJECT_RUN_HISTORY", std::vector<std::string>{
            "launch_id", "schedule_id", "generation", "occurrence_key", "attempt", "workflow_id",
            "workflow_revision", "trigger_kind", "execution_mode", "started_at", "finished_at",
            "outcome", "redacted_error", "created_at"});
    }
    require_columns(connection, required);
}

} // namespace streamfind::detail
