/**
 * @file project.cpp
 * @brief Project persistence, method metadata, workflow execution, and cache storage.
 */

#include "streamfind/project.hpp"
#include "streamfind/execution_timing.hpp"
#include "streamfind/catalogue.hpp"
#include "streamfind/fingerprint.hpp"
#include "streamfind/project_table_store.hpp"
#include "project_schema.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>

#include <functional>
#include <limits>

#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <tuple>

#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <duckdb.h>
#include <arrow/api.h>
#include <arrow/c/bridge.h>

namespace streamfind
{
    std::vector<std::string> workflow_for_each_keys(const WorkflowForEachRuntime &loop, const Json &items)
    {
        if (!items.is_array() || items.empty() || items.size() > loop.max_iterations ||
            (!loop.key_values.is_null() && loop.key_values.size() != items.size()))
            throw Error(ErrorCode::WorkflowValidation, "Invalid items or key count for for_each " + loop.id);
        std::vector<std::string> keys;
        std::set<std::string> unique;
        for (std::size_t index = 0; index < items.size(); ++index) {
            const auto &item = items.at(index);
            Json key;
            if (!loop.key_values.is_null()) key = loop.key_values.at(index);
            else if (!loop.key_field.empty()) {
                if (!item.is_object() || !item.contains(loop.key_field) || !item.at(loop.key_field).is_string())
                    throw Error(ErrorCode::WorkflowValidation, "for_each item requires string key field " + loop.key_field);
                key = item.at(loop.key_field);
            } else {
                if (item.is_object() || item.is_array() || item.is_null())
                    throw Error(ErrorCode::WorkflowValidation, "for_each object items require an explicit key_field");
                key = item;
            }
            const auto value = key.is_string() ? key.get<std::string>() : key.dump();
            if (value.empty() || !unique.insert(value).second)
                throw Error(ErrorCode::WorkflowValidation, "for_each item keys must be non-empty and unique: " + value);
            keys.push_back(value);
        }
        return keys;
    }

    WorkflowOperation workflow_iteration_operation(const WorkflowOperation &operation, std::size_t index,
                                                   const std::string &key)
    {
        const auto marker = operation.scope_path.rfind("/node:");
        if (marker == std::string::npos)
            throw Error(ErrorCode::WorkflowValidation, "for_each operation has no scoped node path");
        auto scoped = operation;
        scoped.scope_path = operation.scope_path.substr(0, marker) + "/iteration:" + std::to_string(index) +
            "/key:" + fingerprint::hash(key) + operation.scope_path.substr(marker);
        scoped.id = "loop-node-" + fingerprint::hash(scoped.scope_path);
        return scoped;
    }

    constexpr int PROJECT_SCHEMA_VERSION = detail::kCurrentProjectSchemaVersion;
    namespace detail
    {

        std::string generated_project_store_id()
        {
            static std::atomic_uint64_t sequence{0};
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            return "store-" + std::to_string(stamp) + "-" +
                   std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
        }

        using Statement = duckdb_prepared_statement;

        std::string quote_identifier(const std::string &value)
        {
            if (value.empty())
                throw Error(ErrorCode::InvalidArgument, "SQL identifier is empty");
            std::string quoted = "\"";
            for (const auto character : value)
            {
                if (character == '"') quoted += '"';
                quoted += character;
            }
            quoted += '"';
            return quoted;
        }

        std::string db_error(duckdb_result &result)
        {
            const char *message = duckdb_result_error(&result);
            return message ? message : "DuckDB operation failed";
        }

        void check(duckdb_state state, const std::string &context)
        {
            if (state == DuckDBError)
            {
                throw Error(ErrorCode::DatabaseError, context);
            }
        }

        class ResultGuard
        {
        public:
            explicit ResultGuard(duckdb_result &result) : result_(result) {}
            ~ResultGuard() { duckdb_destroy_result(&result_); }
            ResultGuard(const ResultGuard &) = delete;
            ResultGuard &operator=(const ResultGuard &) = delete;

        private:
            duckdb_result &result_;
        };

        class QueryDeadlineWatchdog
        {
        public:
            QueryDeadlineWatchdog(duckdb_connection connection, std::uint64_t timeout_ms)
            {
                if (timeout_ms == 0) return;
                if (timeout_ms > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    throw Error(ErrorCode::InvalidArgument, "query timeout exceeds the supported duration");
                thread_ = std::thread([this, connection, timeout_ms] {
                    std::unique_lock lock(mutex_);
                    const auto timed_out = !condition_.wait_for(
                        lock, std::chrono::milliseconds(timeout_ms), [this] { return finished_; });
                    lock.unlock();
                    if (timed_out) {
                        expired_.store(true, std::memory_order_release);
                        duckdb_interrupt(connection);
                    }
                });
            }

            ~QueryDeadlineWatchdog() { stop(); }
            QueryDeadlineWatchdog(const QueryDeadlineWatchdog &) = delete;
            QueryDeadlineWatchdog &operator=(const QueryDeadlineWatchdog &) = delete;

            bool expired() const { return expired_.load(std::memory_order_acquire); }

            void stop()
            {
                if (!thread_.joinable()) return;
                {
                    std::lock_guard lock(mutex_);
                    finished_ = true;
                }
                condition_.notify_all();
                thread_.join();
            }

        private:
            std::atomic_bool expired_{false};
            std::mutex mutex_;
            std::condition_variable condition_;
            bool finished_{false};
            std::thread thread_;
        };

        class StatementGuard
        {
        public:
            explicit StatementGuard(Statement statement) : statement_(statement) {}
            ~StatementGuard()
            {
                if (statement_)
                    duckdb_destroy_prepare(&statement_);
            }
            StatementGuard(const StatementGuard &) = delete;
            StatementGuard &operator=(const StatementGuard &) = delete;

        private:
            Statement statement_;
        };

        class AppenderGuard
        {
        public:
            explicit AppenderGuard(duckdb_appender *appender) : appender_(appender) {}
            ~AppenderGuard()
            {
                if (appender_ && *appender_)
                    duckdb_appender_destroy(appender_);
            }
            AppenderGuard(const AppenderGuard &) = delete;
            AppenderGuard &operator=(const AppenderGuard &) = delete;

        private:
            duckdb_appender *appender_;
        };

        void query(duckdb_connection connection, const std::string &sql,
                   const std::string &context)
        {
            duckdb_result result{};
            if (duckdb_query(connection, sql.c_str(), &result) == DuckDBError)
            {
                const std::string message = context + ": " + db_error(result);
                duckdb_destroy_result(&result);
                throw Error(ErrorCode::DatabaseError, message);
            }
            duckdb_destroy_result(&result);
        }

        template <typename Bind, typename Read>
        void prepared(duckdb_connection connection, const std::string &sql,
                      const std::string &context, Bind bind, Read read)
        {
            Statement statement = nullptr;
            if (duckdb_prepare(connection, sql.c_str(), &statement) == DuckDBError)
            {
                const char *message = statement ? duckdb_prepare_error(statement) : nullptr;
                const std::string error = context + ": " + (message ? message : "prepare failed");
                if (statement)
                    duckdb_destroy_prepare(&statement);
                throw Error(ErrorCode::DatabaseError, error);
            }
            StatementGuard statement_guard(statement);
            bind(statement);
            duckdb_result result{};
            if (duckdb_execute_prepared(statement, &result) == DuckDBError)
            {
                const std::string message = context + ": " + db_error(result);
                duckdb_destroy_result(&result);
                throw Error(ErrorCode::DatabaseError, message);
            }
            ResultGuard result_guard(result);
            read(result);
        }

        std::string value_string(duckdb_result &result, idx_t column, idx_t row)
        {
            char *value = duckdb_value_varchar(&result, column, row);
            if (!value)
                return {};
            std::string output(value);
            duckdb_free(value);
            return output;
        }

        Json parse_json(const std::string &value, const char *context)
        {
            if (value.empty())
                return Json::object();
            try
            {
                return Json::parse(value);
            }
            catch (const std::exception &error)
            {
                throw Error(ErrorCode::SchemaMismatch,
                            std::string(context) + ": invalid JSON: " + error.what());
            }
        }

        std::string json_text(const Json &value)
        {
            return value.is_null() ? "null" : value.dump();
        }


        void bind_text(Statement statement, idx_t index, const std::string &value)
        {
            duckdb_bind_varchar(statement, index, value.c_str());
        }

;

        idx_t project_row_count(duckdb_connection connection)
        {
            duckdb_result result{};
            if (duckdb_query(connection, "SELECT COUNT(*) FROM PROJECT", &result) == DuckDBError)
            {
                const std::string message = db_error(result);
                duckdb_destroy_result(&result);
                throw Error(ErrorCode::DatabaseError, "count PROJECT rows: " + message);
            }
            ResultGuard guard(result);
            return static_cast<idx_t>(duckdb_value_int64(&result, 0, 0));
        }

        void create_schema(duckdb_connection connection)
        {
            query(connection,
                  "CREATE TABLE IF NOT EXISTS PROJECT (workflow JSON, created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, schema_version INTEGER NOT NULL DEFAULT " + std::to_string(PROJECT_SCHEMA_VERSION) + ", framework_version VARCHAR NOT NULL DEFAULT '" STREAMFIND_FRAMEWORK_VERSION "', result_store_id VARCHAR NOT NULL)",
                  "create PROJECT table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS PROJECT_CONFIGURATION (singleton BOOLEAN PRIMARY KEY DEFAULT TRUE, configuration_schema_version INTEGER NOT NULL, configuration_revision BIGINT NOT NULL, settings JSON NOT NULL)",
                  "create PROJECT_CONFIGURATION table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS PROJECT_SCHEDULE_STATE (schedule_id VARCHAR PRIMARY KEY, generation BIGINT NOT NULL, definition JSON NOT NULL DEFAULT '{}', lifecycle VARCHAR NOT NULL, interval_anchor TIMESTAMP, next_due TIMESTAMP, retry_count INTEGER NOT NULL DEFAULT 0, active_occurrence_id VARCHAR, last_diagnostic VARCHAR, updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP)",
                  "create PROJECT_SCHEDULE_STATE table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS PROJECT_SCHEDULE_OCCURRENCE (schedule_id VARCHAR NOT NULL, generation BIGINT NOT NULL, occurrence_key VARCHAR NOT NULL, due_at TIMESTAMP NOT NULL, status VARCHAR NOT NULL, attempt INTEGER NOT NULL DEFAULT 0, active_launch_id VARCHAR, created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, PRIMARY KEY (schedule_id, generation, occurrence_key))",
                  "create PROJECT_SCHEDULE_OCCURRENCE table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS PROJECT_RUN_HISTORY (launch_id VARCHAR PRIMARY KEY, schedule_id VARCHAR, generation BIGINT, occurrence_key VARCHAR, attempt INTEGER NOT NULL DEFAULT 1, workflow_id VARCHAR NOT NULL, workflow_revision BIGINT NOT NULL, trigger_kind VARCHAR NOT NULL, execution_mode VARCHAR NOT NULL, started_at TIMESTAMP, finished_at TIMESTAMP, outcome VARCHAR NOT NULL, redacted_error VARCHAR, created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP)",
                  "create PROJECT_RUN_HISTORY table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS AUDIT_TRAIL (operation_type VARCHAR NOT NULL, object_type VARCHAR NOT NULL, operation_details JSON, created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP)",
                  "create AUDIT_TRAIL table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS WORKFLOW_REVISION (revision INTEGER PRIMARY KEY, workflow JSON NOT NULL, created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP)",
                  "create WORKFLOW_REVISION table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS WORKFLOW_EXECUTION (workflow_revision INTEGER NOT NULL, launch_snapshot JSON NOT NULL DEFAULT '{}', status VARCHAR NOT NULL, progress JSON NOT NULL DEFAULT '{}', result_reference VARCHAR, process_id VARCHAR, server_id VARCHAR, started_at TIMESTAMP, completed_at TIMESTAMP, error VARCHAR, created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP)",
                  "create WORKFLOW_EXECUTION table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS WORKFLOW_EXECUTION_STEP (workflow_revision INTEGER NOT NULL, step_index INTEGER NOT NULL PRIMARY KEY, operation VARCHAR NOT NULL, parameters JSON NOT NULL DEFAULT '{}', parameter_hash VARCHAR NOT NULL, cache_key VARCHAR NOT NULL, status VARCHAR NOT NULL, progress JSON NOT NULL DEFAULT '{}', result_reference VARCHAR, error_code VARCHAR, error_message VARCHAR, started_at TIMESTAMP, completed_at TIMESTAMP, updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP)",
                  "create WORKFLOW_EXECUTION table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS RESULT_REGISTRY (result_id VARCHAR PRIMARY KEY, contract_id VARCHAR NOT NULL, representation VARCHAR NOT NULL, payload JSON, producer_operation VARCHAR NOT NULL, producer_instance VARCHAR NOT NULL, workflow_revision INTEGER NOT NULL, status VARCHAR NOT NULL DEFAULT 'published', created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP)",
                  "create RESULT_REGISTRY table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS RESULT_LINEAGE (result_id VARCHAR NOT NULL, source_result_id VARCHAR NOT NULL, source_port_id VARCHAR, target_port_id VARCHAR, PRIMARY KEY (result_id, source_result_id, source_port_id, target_port_id))",
                  "create RESULT_LINEAGE table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS RESULT_CACHE (fingerprint VARCHAR PRIMARY KEY, operation_id VARCHAR NOT NULL, status VARCHAR NOT NULL DEFAULT 'complete', created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, last_used_at TIMESTAMP)",
                  "create RESULT_CACHE table");
            query(connection,
                  "CREATE TABLE IF NOT EXISTS RESULT_CACHE_OUTPUT (fingerprint VARCHAR NOT NULL, output_port_id VARCHAR NOT NULL, ordinal INTEGER NOT NULL, result_id VARCHAR NOT NULL, PRIMARY KEY (fingerprint, output_port_id, ordinal))",
                  "create RESULT_CACHE_OUTPUT table");
            query(connection,
                  "CREATE INDEX IF NOT EXISTS idx_result_cache_output_result ON RESULT_CACHE_OUTPUT (result_id)",
                  "index RESULT_CACHE_OUTPUT result");
        }

        std::string sql_quote(const std::string &value)
        {
            std::string result = "'";
            for (const char character : value)
                result += character == '\'' ? "''" : std::string(1, character);
            return result + "'";
        }

        std::string identifier_quote(const std::string &value)
        {
            std::string result = "\"";
            for (const char character : value)
                result += character == '"' ? "\"\"" : std::string(1, character);
            return result + "\"";
        }

        Json snapshot_tables(duckdb_connection connection, const std::vector<std::string> &tables)
        {
            Json snapshots = Json::object();
            for (const auto &table : tables)
            {
                Json rows = Json::array();
                duckdb_result result{};
                const std::string filter;
                const std::string sql = "SELECT to_json(t) FROM " + identifier_quote(table) + " t" + filter;
                if (duckdb_query(connection, sql.c_str(), &result) == DuckDBError)
                {
                    const std::string message = db_error(result);
                    duckdb_destroy_result(&result);
                    throw Error(ErrorCode::DatabaseError, "snapshot " + table + ": " + message);
                }
                ResultGuard guard(result);
                for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
                    rows.push_back(parse_json(value_string(result, 0, row), "table snapshot"));
                snapshots[table] = std::move(rows);
            }
            return snapshots;
        }

        void restore_tables(duckdb_connection connection, const Json &snapshots)
        {
            for (auto table = snapshots.begin(); table != snapshots.end(); ++table)
            {
                const std::string table_name = table.key();
                duckdb_result schema{};
                const std::string describe = "DESCRIBE " + identifier_quote(table_name);
                if (duckdb_query(connection, describe.c_str(), &schema) == DuckDBError)
                {
                    const std::string message = db_error(schema);
                    duckdb_destroy_result(&schema);
                    throw Error(ErrorCode::DatabaseError, "describe cached table: " + message);
                }
                ResultGuard schema_guard(schema);
                std::vector<std::pair<std::string, std::string>> columns;
                for (idx_t row = 0; row < duckdb_row_count(&schema); ++row)
                    columns.emplace_back(value_string(schema, 0, row), value_string(schema, 1, row));
                query(connection, "DELETE FROM " + identifier_quote(table_name), "clear cached table");
                for (const auto &row : table.value())
                {
                    std::string sql = "INSERT INTO " + identifier_quote(table_name) + " VALUES (";
                    for (std::size_t index = 0; index < columns.size(); ++index)
                    {
                        if (index)
                            sql += ", ";
                        const auto &value = row.value(columns[index].first, Json(nullptr));
                        if (value.is_null())
                            sql += "NULL";
                        else if (value.is_string())
                            sql += sql_quote(value.get<std::string>());
                        else if (value.is_boolean())
                            sql += value.get<bool>() ? "TRUE" : "FALSE";
                        else
                            sql += value.dump();
                    }
                    sql += ")";
                    query(connection, sql, "restore cached table");
                }
            }
        }

        void initialize_execution_row(duckdb_connection connection, int revision, const std::string &launch_snapshot)
        {
            duckdb_result parent_result{};
            if (duckdb_query(connection, "SELECT process_id FROM WORKFLOW_EXECUTION LIMIT 1", &parent_result) == DuckDBError)
            {
                const std::string message = "inspect workflow execution: " + db_error(parent_result);
                duckdb_destroy_result(&parent_result);
                throw Error(ErrorCode::DatabaseError, message);
            }
            const bool has_parent = duckdb_row_count(&parent_result) != 0;
            duckdb_destroy_result(&parent_result);
            if (!has_parent)
            {
                prepared(connection, "INSERT INTO WORKFLOW_EXECUTION (workflow_revision, launch_snapshot, status, error) VALUES (?, ?, ?, ?)", "write workflow execution", [&](Statement statement)
                         { duckdb_bind_int32(statement, 1, revision); bind_text(statement, 2, launch_snapshot); bind_text(statement, 3, "running"); bind_text(statement, 4, ""); }, [](duckdb_result &) {});
            }
            else
            {
                query(connection, "UPDATE WORKFLOW_EXECUTION SET workflow_revision = " + std::to_string(revision) + ", launch_snapshot = " + sql_quote(launch_snapshot) + ", status = CASE WHEN process_id IS NULL OR process_id = '' THEN 'running' ELSE status END, error = '', updated_at = CURRENT_TIMESTAMP", "update workflow execution");
            }
        }

        void execution_row(duckdb_connection connection, int revision, std::size_t index, const std::string &operation, const std::string &parameter_hash, const Json &inputs, const std::string &status, const std::string &cache_key)
        {
            timing::Scope timing_scope("execution_row");
            prepared(connection, "INSERT INTO WORKFLOW_EXECUTION_STEP (workflow_revision, step_index, operation, parameters, parameter_hash, cache_key, status) VALUES (?, ?, ?, ?::JSON, ?, ?, ?) ON CONFLICT(step_index) DO UPDATE SET workflow_revision = excluded.workflow_revision, operation = excluded.operation, parameters = excluded.parameters, parameter_hash = excluded.parameter_hash, cache_key = excluded.cache_key, status = excluded.status", "write workflow execution entry", [&](Statement statement)
                     { duckdb_bind_int32(statement, 1, revision); duckdb_bind_int32(statement, 2, static_cast<int>(index)); bind_text(statement, 3, operation); bind_text(statement, 4, json_text(inputs)); bind_text(statement, 5, parameter_hash); bind_text(statement, 6, cache_key); bind_text(statement, 7, status); }, [](duckdb_result &) {});
        }

        const char *parameter_type_name(ParameterType type)
        {
            switch (type)
            {
            case ParameterType::string:
                return "string";
            case ParameterType::integer:
                return "integer";
            case ParameterType::real:
                return "real";
            case ParameterType::boolean:
                return "boolean";
            case ParameterType::array:
                return "array";
            case ParameterType::object:
                return "object";
            case ParameterType::table:
                return "table";
            case ParameterType::json_value:
                return "json";
            }
            return "unknown";
        }

        ParameterType parameter_type_from_name(const std::string &name)
        {
            if (name == "string")
                return ParameterType::string;
            if (name == "integer")
                return ParameterType::integer;
            if (name == "real")
                return ParameterType::real;
            if (name == "boolean")
                return ParameterType::boolean;
            if (name == "json")
                return ParameterType::object;
            if (name == "array")
                return ParameterType::array;
            if (name == "object")
                return ParameterType::object;
            if (name == "table")
                return ParameterType::table;
            throw Error(ErrorCode::InvalidArgument, "Unknown parameter type: " + name);
        }

        bool parameter_type_matches(ParameterType type, const Json &value)
        {
            switch (type)
            {
            case ParameterType::string:
                return value.is_string();
            case ParameterType::integer:
                return value.is_number_integer();
            case ParameterType::real:
                return value.is_number();
            case ParameterType::boolean:
                return value.is_boolean();
            case ParameterType::array:
                return value.is_array();
            case ParameterType::object:
                return value.is_object();
            case ParameterType::table:
                return value.is_object() && value.contains("columns");
            case ParameterType::json_value:
                return true;
            }
            return false;
        }

        static std::string workflow_instance_id(const Json &value, const std::string &field)
        {
            if (value.is_number_integer() && value.get<std::int64_t>() > 0)
                return std::to_string(value.get<std::int64_t>());
            throw Error(ErrorCode::WorkflowValidation,
                        field + " must be a positive integer workflow node ID");
        }

        static Json workflow_instance_id_json(const std::string &id)
        {
            std::size_t consumed = 0;
            try {
                const auto numeric_id = std::stoll(id, &consumed);
                if (numeric_id > 0 && consumed == id.size() && std::to_string(numeric_id) == id)
                    return numeric_id;
            } catch (const std::exception &) {
            }
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow node IDs must be positive canonical integers");
        }

    } // namespace detail

    using namespace detail;

    Error::Error(ErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}

    ErrorCode Error::code() const noexcept { return code_; }

    bool valid_execution_transition(ExecutionState from, ExecutionState to) noexcept
    {
        return (from == ExecutionState::queued &&
                (to == ExecutionState::running || to == ExecutionState::cancelled)) ||
               (from == ExecutionState::running &&
                (to == ExecutionState::completed || to == ExecutionState::failed ||
                 to == ExecutionState::cancelling || to == ExecutionState::interrupted)) ||
               (from == ExecutionState::cancelling && to == ExecutionState::cancelled);
    }


    Json TableColumnDefinition::to_json() const
    {
        return {{"name", name}, {"description", description}, {"type", detail::parameter_type_name(type)}, {"required", required}};
    }

    TableColumnDefinition TableColumnDefinition::from_json(const Json &value)
    {
        if (!value.is_object() || !value.contains("name") || !value.contains("type"))
        {
            throw Error(ErrorCode::InvalidArgument, "Table column requires name and type");
        }
        return {value.at("name").get<std::string>(), value.value("description", ""),
                detail::parameter_type_from_name(value.at("type").get<std::string>()),
                value.value("required", true)};
    }

    Json TableSchema::to_json() const
    {
        Json output = Json::array();
        for (const auto &column : columns)
            output.push_back(column.to_json());
        return output;
    }

    TableSchema TableSchema::from_json(const Json &value)
    {
        if (!value.is_array())
            throw Error(ErrorCode::InvalidArgument, "Table schema must be an array");
        TableSchema schema;
        for (const auto &column : value)
            schema.columns.push_back(TableColumnDefinition::from_json(column));
        return schema;
    }

    bool table_contracts_compatible(std::string_view,
                                    std::string_view,
                                    std::string_view provided_type,
                                    std::string_view required_type) noexcept
    {
        return provided_type == "table" && required_type == "table";
    }

    std::size_t Table::row_count() const
    {
        if (columns.empty())
            return 0;
        return std::visit([](const auto &values)
                          { return values.size(); }, columns.front().values);
    }

    void Table::validate(const std::optional<TableSchema> &schema) const
    {
        std::size_t rows = 0;
        bool first = true;
        for (const auto &column : columns)
        {
            if (column.name.empty())
                throw Error(ErrorCode::WorkflowValidation, "Table column name must not be empty");
            const std::size_t length = std::visit([](const auto &values)
                                                  { return values.size(); }, column.values);
            if (first)
            {
                rows = length;
                first = false;
            }
            if (length != rows)
                throw Error(ErrorCode::WorkflowValidation, "Table columns must have equal lengths");
            if (schema)
            {
                const auto it = std::find_if(schema->columns.begin(), schema->columns.end(),
                                             [&](const auto &definition)
                                             { return definition.name == column.name; });
                if (it == schema->columns.end() || it->type != column.type)
                {
                    throw Error(ErrorCode::WorkflowValidation, "Table column does not match its schema: " + column.name);
                }
            }
        }
        if (schema)
        {
            for (const auto &definition : schema->columns)
            {
                const auto it = std::find_if(columns.begin(), columns.end(),
                                             [&](const auto &column)
                                             { return column.name == definition.name; });
                if (definition.required && it == columns.end())
                {
                    throw Error(ErrorCode::WorkflowValidation, "Missing required table column: " + definition.name);
                }
            }
        }
    }

    Json Table::to_json() const
    {
        Json output = Json::array();
        for (const auto &column : columns)
        {
            Json values = Json::array();
            std::visit([&](const auto &items)
                       { for (const auto &item : items) values.push_back(item); }, column.values);
            output.push_back({{"name", column.name}, {"type", detail::parameter_type_name(column.type)}, {"values", values}});
        }
        return {{"columns", output}};
    }

    Table Table::from_json(const Json &value)
    {
        if (!value.is_object() || !value.at("columns").is_array())
        {
            throw Error(ErrorCode::WorkflowValidation, "Table value requires a columns array");
        }
        Table table;
        for (const auto &item : value.at("columns"))
        {
            const auto type = detail::parameter_type_from_name(item.at("type").get<std::string>());
            const Json &values = item.at("values");
            if (!values.is_array())
                throw Error(ErrorCode::WorkflowValidation, "Table column values must be arrays");
            TableColumn column;
            column.name = item.at("name").get<std::string>();
            column.type = type;
            switch (type)
            {
            case ParameterType::string:
                column.values = values.get<std::vector<std::string>>();
                break;
            case ParameterType::integer:
                column.values = values.get<std::vector<std::int64_t>>();
                break;
            case ParameterType::real:
                column.values = values.get<std::vector<double>>();
                break;
            case ParameterType::boolean:
                column.values = values.get<std::vector<bool>>();
                break;
            default:
                throw Error(ErrorCode::WorkflowValidation, "Table columns must be scalar types");
            }
            table.columns.push_back(std::move(column));
        }
        table.validate();
        return table;
    }

    Json TypeDescriptor::to_json() const
    {
        Json output = {{"type", detail::parameter_type_name(kind)}};
        if (kind == ParameterType::json_value)
        {
            output["x-streamfind-json-value"] = true;
        }
        else if (kind == ParameterType::array)
        {
            if (!items)
                throw Error(ErrorCode::InvalidArgument, "Array type requires an items type");
            output["items"] = items->to_json();
        }
        else if (kind == ParameterType::table && table_schema)
        {
            output["columns"] = table_schema->to_json();
        }
        return output;
    }

    TypeDescriptor TypeDescriptor::from_json(const Json &value)
    {
        if (!value.is_object() || !value.contains("type"))
        {
            throw Error(ErrorCode::InvalidArgument, "Type descriptor requires a type");
        }
        TypeDescriptor descriptor;
        descriptor.kind = value.value("x-streamfind-json-value", false)
            ? ParameterType::json_value
            : detail::parameter_type_from_name(value.at("type").get<std::string>());
        if (descriptor.kind == ParameterType::array)
        {
            if (!value.contains("items"))
                throw Error(ErrorCode::InvalidArgument, "Array type requires an items type");
            descriptor.items = std::make_shared<TypeDescriptor>(from_json(value.at("items")));
        }
        else if (descriptor.kind == ParameterType::table && value.contains("columns"))
        {
            descriptor.table_schema = TableSchema::from_json(value.at("columns"));
        }
        return descriptor;
    }

    void TypeDescriptor::validate(const Json &value) const
    {
        if (kind == ParameterType::json_value) return;
        if (kind == ParameterType::array)
        {
            if (!items || !value.is_array())
                throw Error(ErrorCode::WorkflowValidation, "Invalid array parameter");
            for (const auto &item : value)
                items->validate(item);
            return;
        }
        if (kind == ParameterType::table)
        {
            if (value.is_object() && value.contains("$result_ref"))
            {
                const auto &reference = value.at("$result_ref");
                if (!reference.is_string() || reference.get<std::string>().empty())
                    throw Error(ErrorCode::WorkflowValidation,
                                "Table result reference requires a non-empty $result_ref string");
                if (value.contains("result_id") &&
                    (!value.at("result_id").is_string() ||
                     value.at("result_id").get<std::string>() != reference.get<std::string>()))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Table result reference result_id must match $result_ref");
                return;
            }
            if (value.is_array())
            {
                if (!table_schema)
                {
                    for (const auto &row : value)
                        if (!row.is_object())
                            throw Error(ErrorCode::WorkflowValidation,
                                        std::string("Table rows must be objects; found ") + row.type_name());
                    return;
                }
                for (const auto &row : value)
                {
                    if (!row.is_object())
                        throw Error(ErrorCode::WorkflowValidation,
                                    std::string("Table rows must be objects; found ") + row.type_name());
                    for (const auto &[name, item] : row.items())
                    {
                        const auto column = std::find_if(table_schema->columns.begin(), table_schema->columns.end(),
                                                         [&](const auto &candidate) { return candidate.name == name; });
                        if (column == table_schema->columns.end())
                            throw Error(ErrorCode::WorkflowValidation, "Unknown table column: " + name);
                        if (!item.is_null() && !parameter_type_matches(column->type, item))
                            throw Error(ErrorCode::WorkflowValidation, "Invalid value for table column: " + name);
                    }
                    for (const auto &column : table_schema->columns)
                        if (column.required && (!row.contains(column.name) || row.at(column.name).is_null()))
                            throw Error(ErrorCode::WorkflowValidation, "Missing required table column: " + column.name);
                }
                return;
            }
            Table::from_json(value).validate(table_schema);
            return;
        }
        if (!parameter_type_matches(kind, value))
        {
            throw Error(ErrorCode::WorkflowValidation,
                        std::string("Invalid parameter type; expected ") + detail::parameter_type_name(kind));
        }
    }

    Json ParameterDefinition::to_json() const
    {
        auto output = Json{{"name", name}, {"description", description}, {"type", type.to_json()}, {"default", default_value}, {"required", required}, {"example", example}, {"constraints", constraints}, {"ui", ui}};
        if (!semantic_contract.empty()) output["semantic_contract"] = semantic_contract;
        if (!output_context_kind.empty()) output["output_context_kind"] = output_context_kind;
        if (!output_context_port.empty()) output["output_context_port"] = output_context_port;
        return output;
    }

    ParameterDefinition ParameterDefinition::from_json(const Json &value)
    {
        if (!value.is_object() || !value.contains("name") || !value.contains("type"))
        {
            throw Error(ErrorCode::InvalidArgument, "Parameter definition requires name and type");
        }
        ParameterDefinition definition;
        definition.name = value.at("name").get<std::string>();
        definition.description = value.value("description", "");
        const auto type_value = value.at("type");
        definition.type = TypeDescriptor::from_json(type_value);
        definition.default_value = value.value("default", Json(nullptr));
        definition.required = value.value("required", false);
        definition.example = value.value("example", Json(nullptr));
        definition.constraints = value.value("constraints", Json::object());
        definition.ui = value.value("ui", Json::object());
        definition.semantic_contract = value.value("semantic_contract", type_value.value("x-streamfind-semantic-contract", ""));
        definition.output_context_kind = value.value("output_context_kind", "");
        definition.output_context_port = value.value("output_context_port", "");
        return definition;
    }

    Json ParameterSchema::to_json() const
    {
        Json output = Json::array();
        for (const auto &definition : definitions)
            output.push_back(definition.to_json());
        return output;
    }

    ParameterSchema ParameterSchema::from_json(const Json &value)
    {
        if (!value.is_array())
            throw Error(ErrorCode::InvalidArgument, "Parameter schema must be an array");
        ParameterSchema schema;
        for (const auto &item : value)
            schema.definitions.push_back(ParameterDefinition::from_json(item));
        return schema;
    }

    Json ParameterSchema::resolve_and_validate(const Json &values) const
    {
        if (!values.is_null() && !values.is_object())
        {
            throw Error(ErrorCode::WorkflowValidation, "Method parameters must be an object");
        }
        Json resolved = Json::object();
        for (const auto &definition : definitions)
        {
            if (!definition.default_value.is_null())
                resolved[definition.name] = definition.default_value;
            if (definition.required && definition.default_value.is_null() &&
                (!values.is_object() || !values.contains(definition.name)))
            {
                throw Error(ErrorCode::WorkflowValidation,
                            "Missing required parameter: " + definition.name);
            }
        }
        if (values.is_object())
        {
            for (const auto &[name, value] : values.items())
            {
                const auto it = std::find_if(definitions.begin(), definitions.end(),
                                             [&](const auto &definition)
                                             { return definition.name == name; });
                if (it == definitions.end())
                {
                    throw Error(ErrorCode::WorkflowValidation, "Unknown parameter: " + name);
                }
                resolved[name] = value;
            }
        }
        for (const auto &definition : definitions)
        {
            if (!resolved.contains(definition.name))
                continue;
            if (definition.constraints.is_string())
            {
                const auto allowed = definition.constraints.get<std::string>();
                const auto first = allowed.find_first_not_of(" \t\r\n");
                const bool numeric_type = definition.type.kind == ParameterType::integer ||
                                          definition.type.kind == ParameterType::real;
                if (numeric_type && first != std::string::npos)
                {
                    const auto &value = resolved.at(definition.name);
                    if (!value.is_number() ||
                        (definition.type.kind == ParameterType::integer &&
                         !value.is_number_integer() && !value.is_number_unsigned()))
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Invalid value for parameter '" + definition.name + "'; expected a number satisfying: " +
                                        allowed);
                    const auto number = value.get<long double>();
                    std::optional<long double> minimum;
                    std::optional<long double> maximum;
                    if (allowed[first] == '{')
                    {
                        const auto schema = Json::parse(allowed);
                        if (schema.contains("minimum") && schema.at("minimum").is_number())
                            minimum = schema.at("minimum").get<long double>();
                        if (schema.contains("maximum") && schema.at("maximum").is_number())
                            maximum = schema.at("maximum").get<long double>();
                    }
                    else
                    {
                        static const std::regex minimum_pattern(R"((?:integer\s*>=\s*|minimum\s*:\s*)(-?\d+))");
                        static const std::regex maximum_pattern(R"((?:integer\s*<=\s*|<=\s*)(-?\d+))");
                        std::smatch match;
                        if (std::regex_search(allowed, match, minimum_pattern))
                            minimum = std::stold(match[1].str());
                        if (std::regex_search(allowed, match, maximum_pattern))
                            maximum = std::stold(match[1].str());
                    }
                    if ((minimum && number < *minimum) || (maximum && number > *maximum))
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Invalid value for parameter '" + definition.name + "'; expected: " + allowed);
                }
                else if (first != std::string::npos && allowed[first] != '{')
                {
                    if (!resolved.at(definition.name).is_string())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Invalid value for parameter '" + definition.name + "'; expected one of: " + allowed);
                    std::stringstream choices(allowed);
                    std::string choice;
                    bool matched = false;
                    while (std::getline(choices, choice, '|'))
                    {
                        if (choice == resolved.at(definition.name).get<std::string>())
                        {
                            matched = true;
                            break;
                        }
                    }
                    if (!matched)
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Invalid value for parameter '" + definition.name + "'; expected one of: " + allowed);
                }
                else if (first != std::string::npos && allowed[first] == '{')
                {
                    const auto schema = Json::parse(allowed);
                    if (schema.contains("enum") && schema.at("enum").is_array())
                    {
                        const auto &value = resolved.at(definition.name);
                        const auto matched = std::any_of(schema.at("enum").begin(), schema.at("enum").end(),
                                                         [&](const auto &candidate) { return candidate == value; });
                        if (!matched)
                            throw Error(ErrorCode::WorkflowValidation,
                                        "Invalid value for parameter '" + definition.name + "'; expected one of: " +
                                            schema.at("enum").dump());
                    }
                }
            }
            try
            {
                definition.type.validate(resolved.at(definition.name));
            }
            catch (const std::exception &error)
            {
                throw Error(ErrorCode::WorkflowValidation,
                            "Invalid parameter '" + definition.name + "': " + error.what());
            }
        }
        return resolved;
    }

    Json ParameterValues::to_json() const { return values; }

    ParameterValues ParameterValues::from_json(const Json &value)
    {
        if (!value.is_null() && !value.is_object())
        {
            throw Error(ErrorCode::WorkflowValidation, "Parameter values must be an object");
        }
        return {value.is_null() ? Json::object() : value};
    }

    class ProjectMethodExecutionContext final : public sdk::MethodExecutionContext
    {
    public:
        ProjectMethodExecutionContext(Project &project, const sdk::ExecutionServices &services)
            : project_(project), services_(services) {}

        Json query(std::string_view sql) const override { return project_.query_json(std::string(sql)); }
        void execute(std::string_view sql) override { project_.execute_sql(std::string(sql)); }
        bool has_table(std::string_view table_name) const override {
            return ProjectTableStore(project_).has_table(std::string(table_name));
        }
        bool cancellation_requested() const noexcept override {
            return services_.cancellation_requested && services_.cancellation_requested();
        }
        void report_progress(double fraction, std::string_view message) override {
            if (services_.report_progress) services_.report_progress(fraction, message);
        }
        void log(std::string_view level, std::string_view message) override {
            if (services_.log) services_.log(level, message);
        }

    private:
        Project &project_;
        const sdk::ExecutionServices &services_;
    };

    Method::Method(MethodDefinition definition, MethodExecutor executor,
                   MethodValidator validator, sdk::ContextMethodExecutor context_executor)
        : definition_(std::move(definition)), executor_(std::move(executor)),
          validator_(std::move(validator)), context_executor_(std::move(context_executor))
    {
        if (definition_.id.empty())
        {
            throw Error(ErrorCode::InvalidArgument, "Method id must not be empty");
        }
        std::vector<std::string> parameter_names;
        for (const auto &parameter : definition_.parameters.definitions)
        {
            if (parameter.name.empty() ||
                std::find(parameter_names.begin(), parameter_names.end(), parameter.name) != parameter_names.end())
            {
                throw Error(ErrorCode::InvalidArgument, "Method parameter names must be unique and non-empty");
            }
            parameter_names.push_back(parameter.name);
        }
    }

    const MethodDefinition &Method::definition() const noexcept { return definition_; }

    Json Method::to_json() const
    {
        return {
            {"id", definition_.id}, {"name", definition_.name}, {"description", definition_.description}, {"version", definition_.version}, {"plugin", definition_.plugin}, {"reads", definition_.reads}, {"single_occurrence", definition_.single_occurrence}, {"developer", definition_.developer}, {"contact", definition_.contact}, {"link", definition_.link}, {"doi", definition_.doi}, {"parameters", definition_.parameters.to_json()}, {"writes", definition_.writes}};
    }

    MethodDefinition Method::definition_from_json(const Json &value)
    {
        if (!value.is_object() || !value.contains("id"))
        {
            throw Error(ErrorCode::InvalidArgument, "Method metadata requires an id");
        }
        MethodDefinition definition;
        definition.id = value.at("id").get<std::string>();
        definition.name = value.value("name", definition.id);
        definition.description = value.value("description", "");
        definition.version = value.value("version", "1");
        definition.plugin = value.value("plugin", "");
        definition.reads = value.value("reads", std::vector<std::string>{});
        definition.single_occurrence = value.value("single_occurrence", false);
        definition.developer = value.value("developer", "");
        definition.contact = value.value("contact", "");
        definition.link = value.value("link", "");
        definition.doi = value.value("doi", "");
        definition.parameters = ParameterSchema::from_json(value.value("parameters", Json::array()));

        definition.writes = value.value("writes", std::vector<std::string>{});
        return definition;
    }

    Json Method::resolve_parameters(const Json &value) const
    {
        Json resolved = definition_.parameters.resolve_and_validate(value);
        validate_parameters(resolved);
        return resolved;
    }

    void Method::validate_parameters(const Json &value) const
    {
        if (!validator_)
            return;
        try
        {
            validator_(value);
        }
        catch (const Error &)
        {
            throw;
        }
        catch (const std::exception &error)
        {
            throw Error(ErrorCode::WorkflowValidation,
                        definition_.id + ": invalid parameters: " + error.what());
        }
    }

    Json Method::run(Project &project, const Json &parameters,
                     const sdk::ExecutionServices &services) const
    {
        if (!executor_ && !context_executor_)
        {
            throw Error(ErrorCode::MethodExecution,
                        "Method has no implementation: " + definition_.id);
        }
        try
        {
            const auto resolved = resolve_parameters(parameters);
            if (context_executor_)
            {
                ProjectMethodExecutionContext context(project, services);
                return context_executor_(context, resolved);
            }
            return executor_(project, resolved);
        }
        catch (const Error &)
        {
            throw;
        }
        catch (const std::exception &error)
        {
            throw Error(ErrorCode::MethodExecution,
                        definition_.id + ": " + error.what());
        }
    }

    void MethodRegistry::register_method(Method method)
    {
        if (find(method.definition().id))
        {
            throw Error(ErrorCode::InvalidArgument,
                        "Method already registered: " + method.definition().id);
        }
        methods_.push_back(std::move(method));
    }

    const Method *MethodRegistry::find(const std::string &id) const noexcept
    {
        const auto it = std::find_if(methods_.begin(), methods_.end(),
                                     [&](const Method &method)
                                     { return method.definition().id == id; });
        return it == methods_.end() ? nullptr : &*it;
    }

    std::vector<MethodDefinition> MethodRegistry::list(const std::string &plugin) const
    {
        std::vector<MethodDefinition> output;
        output.reserve(methods_.size());
        for (const auto &method : methods_)
        {
            if (plugin.empty() || method.definition().plugin == plugin)
                output.push_back(method.definition());
        }
        return output;
    }

    Json OperationDefinition::Port::to_json() const
    {
        return {{"id", id},
                {"semantic_contract", semantic_contract},
                {"cardinality", cardinality},
                {"representations", representations},
                {"optional", optional},
                {"schema", schema}};
    }

    OperationDefinition::Port OperationDefinition::Port::from_json(const Json &value)
    {
        if (!value.is_object() || value.value("id", "").empty())
            throw Error(ErrorCode::SchemaMismatch, "Operation port requires a non-empty id");
        Port port;
        port.id = value.at("id").get<std::string>();
        port.semantic_contract = value.value("semantic_contract", "");
        port.cardinality = value.value("cardinality", "one");
        port.representations = value.value("representations", std::vector<std::string>{});
        port.optional = value.value("optional", false);
        port.schema = value.value("schema", Json::object());
        if (port.semantic_contract.empty())
            throw Error(ErrorCode::SchemaMismatch, "Operation port requires semantic_contract: " + port.id);
        if (port.cardinality != "one" && port.cardinality != "many")
            throw Error(ErrorCode::SchemaMismatch, "Invalid operation port cardinality: " + port.id);
        return port;
    }

    Operation::Operation(OperationDefinition definition,
                         WorkflowOperationExecutor executor,
                         OperationValidator validator)
        : definition_(std::move(definition)), validator_(std::move(validator)),
          executor_(std::move(executor))
    {
        if (definition_.id.empty())
            throw Error(ErrorCode::InvalidArgument, "Operation id must not be empty");
        const auto valid_effect = definition_.execution_effect == "unspecified" ||
            definition_.execution_effect == "pure" ||
            definition_.execution_effect == "external_read" ||
            definition_.execution_effect == "external_write" ||
            definition_.execution_effect == "workflow_state_read" ||
            definition_.execution_effect == "workflow_state_write" ||
            definition_.execution_effect == "fresh_acquisition";
        if (!valid_effect)
            throw Error(ErrorCode::SchemaMismatch,
                        "Invalid operation execution effect: " + definition_.execution_effect);
        const bool state_effect = definition_.execution_effect == "workflow_state_read" ||
                                  definition_.execution_effect == "workflow_state_write";
        if ((definition_.operation_role == "variable") != state_effect)
            throw Error(ErrorCode::SchemaMismatch,
                        "Variable operations must declare a workflow state effect: " + definition_.id);
        const auto &action = definition_.variable_action;
        if ((definition_.operation_role == "variable" &&
             (action != "create" && action != "get" && action != "set")) ||
            (definition_.operation_role != "variable" && !action.empty()) ||
            (definition_.operation_role == "variable" &&
             definition_.execution_effect != (action == "get" ? "workflow_state_read" : "workflow_state_write")))
            throw Error(ErrorCode::SchemaMismatch, "Invalid variable action: " + definition_.id);
        const auto valid_retry_safety = definition_.retry_safety == "unspecified" ||
            definition_.retry_safety == "safe" ||
            definition_.retry_safety == "idempotent" ||
            definition_.retry_safety == "requires_idempotency_key" ||
            definition_.retry_safety == "reconcile_uncertain" ||
            definition_.retry_safety == "never";
        if (!valid_retry_safety)
            throw Error(ErrorCode::SchemaMismatch,
                        "Invalid operation retry safety: " + definition_.retry_safety);
        if (definition_.cacheable &&
            (definition_.execution_effect == "external_write" ||
             definition_.execution_effect == "workflow_state_read" ||
             definition_.execution_effect == "workflow_state_write" ||
             definition_.execution_effect == "fresh_acquisition"))
            throw Error(ErrorCode::SchemaMismatch,
                          "Operations with workflow state, external writes or fresh acquisitions cannot be cacheable: " +
                            definition_.id);
    }
    const OperationDefinition &Operation::definition() const noexcept { return definition_; }
    Json Operation::to_json() const
    {
        Json input_ports = Json::array();
        for (const auto &port : definition_.input_ports)
            input_ports.push_back(port.to_json());
        for (const auto &port : definition_.execution_inputs)
            input_ports.push_back(port.to_json());
        Json output_ports = Json::array();
        for (const auto &port : definition_.output_ports)
            output_ports.push_back(port.to_json());
        for (const auto &port : definition_.execution_outputs)
            output_ports.push_back(port.to_json());
        return {{"id", definition_.id},
                {"name", definition_.name},
                {"description", definition_.description},
                {"plugin", definition_.plugin},
                {"version", definition_.version},
                {"operation_role", definition_.operation_role},
                {"operation_class", definition_.operation_class},
                {"variable_action", definition_.variable_action},
                {"inherit_input_context", definition_.inherit_input_context},
                {"project_entry", definition_.project_entry},
                {"cacheable", definition_.cacheable},
                {"execution_effect", definition_.execution_effect},
                {"retry_safety", definition_.retry_safety},

                {"parameters", definition_.parameters.to_json()},
                {"input_ports", input_ports},
                {"output_ports", output_ports}};
    }
    Json Operation::resolve_parameters(const Json &value) const { return definition_.parameters.resolve_and_validate(value); }

    static std::string canonical_table_type(const Json &column)
    {
        auto type = column.value("type", std::string{});
        if (type == "number") return "real";
        if (type == "json") return "object";
        return type;
    }

    static bool table_column_matches(const Json &expected, const Json &actual)
    {
        if (canonical_table_type(expected) != canonical_table_type(actual)) return false;
        if (expected.contains("x-streamfind-nullable") &&
            !expected.at("x-streamfind-nullable").get<bool>() &&
            actual.value("nullable", true))
            return false;
        if (expected.contains("items"))
            return actual.contains("items") && table_column_matches(expected.at("items"), actual.at("items"));
        return true;
    }

    static void validate_connected_table(OperationExecutionContext &context, const std::string &operation,
                                         const std::string &instance, const std::string &port,
                                         const Json &input, const Json &expected_schema)
    {
        if (!input.is_object())
            throw Error(ErrorCode::WorkflowValidation, operation + "." + port + " requires a result table reference");
        auto id = input.value("$result_ref", input.value("result_id", std::string{}));
        if (id.empty()) {
            const auto reference = input.value("result_ref", input.value("payload_ref", std::string{}));
            if (reference.starts_with("result:")) id = reference.substr(7);
        }
        const auto label = operation + "." + port + " (result " + id + ")";
        if (id.empty()) throw Error(ErrorCode::WorkflowValidation, label + " requires a result table ID");
        const auto descriptor = data_proxy::Envelope::from_json(context.request_data(data_proxy::request(
            "validate-table-" + port, context.data_proxy_session_id(), context.data_proxy_run_id(), {}, instance, {},
            Json{{"method", "describe_result"}, {"result_id", id}})));
        if (!descriptor.error_code.empty())
            throw Error(ErrorCode::WorkflowValidation, label + ": " + descriptor.error_message);
        const auto format = descriptor.payload.value("format", std::string{});
        if (descriptor.payload.value("kind", "") != "table" ||
            (format != "arrow-ipc-file" && format != "table-segments"))
            throw Error(ErrorCode::WorkflowValidation, label + " requires an Arrow table");
        const auto expected = expected_schema.value("properties", Json::object());
        const auto actual = descriptor.payload.value("schema", Json::array());
        if (!actual.is_array())
            throw Error(ErrorCode::WorkflowValidation, label + " has an invalid table schema");
        for (const auto &[name, property] : expected.items()) {
            const auto field = std::find_if(actual.begin(), actual.end(), [&](const Json &column) {
                return column.value("name", "") == name;
            });
            const auto expected_column = property.is_object() &&
                property.value("type", std::string{}) == "array" && property.contains("items")
                ? property.at("items") : property;
            if (field == actual.end()) {
                if (!expected_column.value("x-streamfind-required", true)) continue;
                throw Error(ErrorCode::WorkflowValidation, label + " is missing column " + name);
            }
            if (expected_column.value("x-streamfind-nullable", true) == false && field->value("nullable", true))
                throw Error(ErrorCode::WorkflowValidation, label + " requires non-nullable column " + name);
            if (!table_column_matches(expected_column, *field))
                throw Error(ErrorCode::WorkflowValidation, label + " has an incompatible type for column " + name +
                            " (expected " + canonical_table_type(expected_column) +
                            ", got " + canonical_table_type(*field) + ")");
        }
    }

    Json Operation::run_context(OperationExecutionContext &context, const Json &value,
                                const std::string &operation_instance,
                                const Json &inputs) const
    {
        if (!executor_)
            throw Error(ErrorCode::MethodExecution, "Operation has no workflow implementation: " + definition_.id);
        try {
            Json parameter_values = value;
            if (inputs.is_object()) {
                for (auto it = inputs.begin(); it != inputs.end(); ++it) {
                    if (it.key().rfind("parameter:", 0) == 0)
                        parameter_values[it.key().substr(std::string("parameter:").size())] = it.value();
                }
            }
            const auto resolved = resolve_parameters(parameter_values);
            if (validator_) validator_(resolved);
            for (const auto &port : definition_.input_ports) {
                if (port.schema.value("type", "") != "table" || !inputs.contains(port.id)) continue;
                if (port.cardinality == "many") {
                    const auto &references = inputs.at(port.id);
                    if (!references.is_array())
                        throw Error(ErrorCode::WorkflowValidation,
                                    definition_.id + "." + port.id + " requires an array of table references");
                    for (const auto &reference : references)
                        validate_connected_table(context, definition_.id, operation_instance, port.id,
                                                 reference, port.schema);
                } else {
                    validate_connected_table(context, definition_.id, operation_instance, port.id,
                                             inputs.at(port.id), port.schema);
                }
            }
            for (const auto &parameter : definition_.parameters.definitions) {
                const auto input = resolved.find(parameter.name);
                if (parameter.type.kind == ParameterType::table && input != resolved.end() &&
                    input->is_object() && input->contains("$result_ref"))
                    validate_connected_table(context, definition_.id, operation_instance,
                                             "parameter:" + parameter.name, *input, parameter.table_input_schema);
            }
            auto result = executor_(context, resolved, operation_instance, inputs);

            const auto typed_artifact_descriptor = [](const Json &schema, const Json &payload) {
                const auto element_type = [](const Json &value) -> std::string {
                    const auto type = value.value("type", std::string{});
                    if (type == "string" || type == "path") return "string";
                    if (type == "boolean") return "boolean";
                    if (type == "integer") return "int64";
                    if (type == "number" || type == "real") return "float64";
                    return {};
                };
                const auto type = schema.value("type", std::string{});
                if (type == "string" || type == "path" || type == "boolean" ||
                    type == "integer" || type == "number" || type == "real") {
                    const auto nullable = schema.find("x-streamfind-nullable");
                    if (nullable == schema.end() || !nullable->is_boolean()) return Json();
                    const auto primitive = element_type(schema);
                    if (primitive.empty()) return Json();
                    return Json{{"schema_version", 1}, {"shape", "scalar"},
                                {"element_type", primitive}, {"nullable", *nullable}};
                }
                if (type == "array") {
                    const auto item = schema.value("items", Json::object());
                    if (item.value("type", std::string{}) == "array" && payload.is_array()) {
                        Json current_schema = schema;
                        const Json *current = &payload;
                        Json dimensions = Json::array(), axes = Json::array();
                        while (current_schema.value("type", std::string{}) == "array") {
                            const auto declared_axes = current_schema.value("x-streamfind-axes", Json::array());
                            if (!current->is_array() || declared_axes.size() != 1 || !declared_axes.at(0).contains("id")) return Json();
                            dimensions.push_back(current->size());
                            axes.push_back({{"id", declared_axes.at(0).at("id")}});
                            current_schema = current_schema.value("items", Json::object());
                            if (current->empty()) return Json();
                            current = &current->at(0);
                        }
                        const auto primitive = element_type(current_schema);
                        if (primitive.empty()) return Json();
                        return Json{{"schema_version", 1}, {"shape", "array"}, {"element_type", primitive},
                                    {"dimensions", dimensions}, {"axes", axes}, {"element_nullable", false},
                                    {"layout", "row_major"}};
                    }
                    const auto primitive = element_type(item);
                    const auto axes = schema.value("x-streamfind-axes", Json::array());
                    const auto nullable = item.find("x-streamfind-nullable");
                    const auto layout = schema.value("x-streamfind-array-layout", std::string{});
                    if (!payload.is_array() || primitive.empty() || !axes.is_array() || axes.size() != 1 ||
                        nullable == item.end() || !nullable->is_boolean() || layout.empty())
                        return Json();
                    Json axis = Json::object();
                    if (!axes.at(0).is_object() || !axes.at(0).contains("id")) return Json();
                    axis["id"] = axes.at(0).at("id");
                    for (const auto &element : payload)
                        if (element.is_array() || element.is_object()) return Json();
                    return Json{{"schema_version", 1}, {"shape", "array"},
                                {"element_type", primitive},
                                {"dimensions", Json::array({payload.size()})},
                                {"axes", Json::array({axis})},
                                {"element_nullable", *nullable}, {"layout", layout}};
                }
                if (type == "object" && payload.is_object()) {
                    const auto properties = schema.value("properties", Json::object());
                    const auto nullable = schema.find("x-streamfind-nullable");
                    if (!properties.is_object() || properties.empty() || nullable == schema.end() ||
                        !nullable->is_boolean()) return Json();
                    const auto required = schema.value("required", Json::array());
                    Json fields = Json::array();
                    for (const auto &[name, property] : properties.items()) {
                        const auto primitive = element_type(property);
                        const auto field_nullable = property.find("x-streamfind-nullable");
                        if (primitive.empty() || field_nullable == property.end() ||
                            !field_nullable->is_boolean()) return Json();
                        const bool field_required = required.is_array() &&
                            std::find(required.begin(), required.end(), Json(name)) != required.end();
                        fields.push_back({{"name", name}, {"element_type", primitive},
                                          {"required", field_required}, {"nullable", *field_nullable}});
                    }
                    return Json{{"schema_version", 1}, {"shape", "record"},
                                {"nullable", *nullable}, {"fields", std::move(fields)}};
                }
                return Json();
            };

            const auto emitted_reference = [&](const std::string &port_id,
                                               const std::string &contract_id) -> const Json * {
                if (!result.is_object() || !result.contains("emitted_results") ||
                    !result.at("emitted_results").is_object()) return nullptr;
                const auto &emitted = result.at("emitted_results");
                if (emitted.contains(port_id) && emitted.at(port_id).is_object()) return &emitted.at(port_id);
                if (emitted.contains(contract_id) && emitted.at(contract_id).is_object()) return &emitted.at(contract_id);
                return nullptr;
            };
            for (const auto &port : definition_.output_ports) {
                if (port.semantic_contract.empty() || port.optional) continue;
                const auto *emitted = emitted_reference(port.id, port.semantic_contract);
                if (port.schema.value("type", "") == "table") {
                    if (emitted == nullptr ||
                        (!emitted->contains("result_id") && !emitted->contains("payload_ref")))
                        throw Error(ErrorCode::MethodExecution,
                                    "operation did not publish table output " + port.semantic_contract);
                    continue;
                }
                if (emitted != nullptr) continue;
                Json payload = result;
                if (result.is_object()) {
                    if (result.contains(port.id)) payload = result.at(port.id);
                    else if (result.contains(port.semantic_contract)) payload = result.at(port.semantic_contract);
                }
                Json output_descriptor = Json{
                    {"contract_id", port.semantic_contract}, {"kind", "json"},
                    {"output_port", port.id},
                    {"format", "json"}, {"media_type", "application/json"},
                    {"producer_operation", definition_.id},
                    {"producer_instance", operation_instance},
                    {"workflow_revision", context.workflow_revision()}};
                const auto artifact = typed_artifact_descriptor(port.schema, payload);
                if (!artifact.is_null()) output_descriptor["artifact"] = artifact;
                if (artifact.is_object() && artifact.value("shape", std::string{}) == "array" &&
                    artifact.at("dimensions").size() > 1) {
                    Json flat = Json::array();
                    const auto flatten = [&](const auto &self, const Json &value, std::size_t depth) -> void {
                        if (depth == artifact.at("dimensions").size()) { flat.push_back(value); return; }
                        if (!value.is_array() || value.size() != artifact.at("dimensions").at(depth).get<std::size_t>())
                            throw std::invalid_argument("Nonrectangular array output " + port.id);
                        for (const auto &child : value) self(self, child, depth + 1);
                    };
                    flatten(flatten, payload, 0);
                    payload = std::move(flat);
                }
                const Json allocation = context.outputs().begin(output_descriptor);
                const auto handle = allocation.value("output_handle", std::string{});
                if (handle.empty()) throw Error(ErrorCode::MethodExecution,
                                                "runtime did not allocate JSON output " + port.semantic_contract);
                try {
                    const auto text = payload.dump();
                    context.outputs().write(handle, 0,
                                            std::vector<unsigned char>(text.begin(), text.end()));
                    const auto reference = context.outputs().finish(handle, Json{
                        {"contract_id", port.semantic_contract}, {"kind", "json"},
                        {"media_type", "application/json"},
                        {"producer_operation", definition_.id},
                        {"producer_instance", operation_instance},
                        {"workflow_revision", context.workflow_revision()}});
                    if (!result.is_object()) result = Json::object();
                    if (!result.contains("emitted_results") || !result.at("emitted_results").is_object())
                        result["emitted_results"] = Json::object();
                    result["emitted_results"][port.id] = reference;
                } catch (...) {
                    context.outputs().abort(handle, "operation JSON output failed");
                    throw;
                }
            }
            return result;
        } catch (const Error &) {
            throw;
        } catch (const std::exception &error) {
            throw Error(ErrorCode::MethodExecution, definition_.id + ": " + error.what());
        }
    }

    void OperationRegistry::register_operation(Operation operation)
    {
        if (find(operation.definition().id))
            throw Error(ErrorCode::InvalidArgument, "Operation already registered: " + operation.definition().id);
        operations_.push_back(std::move(operation));
    }
    const Operation *OperationRegistry::find(const std::string &id) const noexcept
    {
        const auto it = std::find_if(operations_.begin(), operations_.end(), [&](const Operation &operation)
                                     { return operation.definition().id == id; });
        return it == operations_.end() ? nullptr : &*it;
    }
    std::vector<OperationDefinition> OperationRegistry::list(const std::string &plugin) const
    {
        std::vector<OperationDefinition> output;
        for (const auto &operation : operations_)
            if (plugin.empty() || operation.definition().plugin == plugin)
                output.push_back(operation.definition());
        return output;
    }


    Json WorkflowOperation::to_json() const
    {
        if (id.empty() || operation.empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation requires a non-empty id and operation");
        Json output = {{"id", workflow_instance_id_json(id)}, {"operation", operation},
                       {"parameters", parameters.to_json()}, {"inputs", inputs}};
        if (!position.empty()) output["position"] = position;
        if (parameters_expanded.has_value()) output["parameters_expanded"] = *parameters_expanded;
        return output;
    }

    WorkflowOperation WorkflowOperation::from_json(const Json &value)
    {
        if (!value.is_object() || !value.contains("id") ||
            !value.contains("operation") || !value.at("operation").is_string() ||
            value.at("operation").get<std::string>().empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation requires an id and non-empty operation");
        for (auto item = value.begin(); item != value.end(); ++item)
            if (item.key() != "id" && item.key() != "operation" && item.key() != "parameters" &&
                item.key() != "inputs" && item.key() != "position" &&
                item.key() != "parameters_expanded")
                throw Error(ErrorCode::WorkflowValidation, "Unknown workflow operation field: " + item.key());
        WorkflowOperation output;
        output.id = workflow_instance_id(value.at("id"), "Workflow operation id");
        output.operation = value.at("operation").get<std::string>();
        if (!value.contains("parameters") || !value.at("parameters").is_object())
            throw Error(ErrorCode::WorkflowValidation, "Workflow operation parameters must be an object: " + output.id);
        output.parameters = ParameterValues::from_json(value.at("parameters"));
        output.inputs = value.value("inputs", Json::object());
        if (!output.inputs.is_object())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation inputs must be an object: " + output.id);
        output.position = value.value("position", Json::object());
        if (value.contains("parameters_expanded")) {
            if (!value.at("parameters_expanded").is_boolean())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow operation parameters_expanded must be Boolean: " + output.id);
            output.parameters_expanded = value.at("parameters_expanded").get<bool>();
        }
        if (!output.position.is_object())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation position must be an object: " + output.id);
        if (!output.position.empty() &&
            (output.position.size() != 2 || !output.position.contains("x") || !output.position.contains("y") ||
             !output.position.at("x").is_number() || !output.position.at("y").is_number()))
            throw Error(ErrorCode::WorkflowValidation, "Workflow operation position requires numeric x and y: " + output.id);
        return output;
    }

    Json WorkflowConnection::to_json() const
    {
        if (source_operation.empty() || target_operation.empty() ||
            source_port.empty() || target_port.empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow connection requires operation ids and ports");
        return {{"source_operation", workflow_instance_id_json(source_operation)},
                {"source_port", source_port},
                {"target_operation", workflow_instance_id_json(target_operation)},
                {"target_port", target_port}};
    }

    WorkflowConnection WorkflowConnection::from_json(const Json &value)
    {
        if (!value.is_object())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow connection must be an object");
        if (!value.contains("source_operation") ||
            !value.contains("target_operation") ||
            !value.contains("source_port") || !value.at("source_port").is_string() ||
            !value.contains("target_port") || !value.at("target_port").is_string())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow connection requires source and target operation ids and ports");
        for (auto item = value.begin(); item != value.end(); ++item)
            if (item.key() != "source_operation" && item.key() != "source_port" && item.key() != "target_operation" && item.key() != "target_port")
                throw Error(ErrorCode::WorkflowValidation, "Unknown workflow connection field: " + item.key());
        WorkflowConnection output{
            workflow_instance_id(value.at("source_operation"), "Workflow connection source operation id"),
            value.at("source_port").get<std::string>(),
            workflow_instance_id(value.at("target_operation"), "Workflow connection target operation id"),
            value.at("target_port").get<std::string>()};
        if (output.source_port.empty() || output.target_port.empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow connection requires source and target operation ports");
        return output;
    }


    static bool workflow_parameter_accepts_output(ParameterType target_kind,
                                                  const Json &source_schema)
    {
        const auto source_type = source_schema.value("type", std::string{});
        if (source_type.empty()) return false;
        if (source_schema.value("x-streamfind-json-value", false))
            return target_kind == ParameterType::json_value;
        switch (target_kind) {
        case ParameterType::string:
            return source_type == "string" || source_type == "path";
        case ParameterType::integer:
            return source_type == "integer";
        case ParameterType::real:
            return source_type == "real" || source_type == "number";
        case ParameterType::boolean:
            return source_type == "boolean";
        case ParameterType::array:
            return source_type == "array";
        case ParameterType::object:
            return source_type == "json" || source_type == "object";
        case ParameterType::table:
            return source_type == "table";
        case ParameterType::json_value:
            return source_type == "json";
        }
        return false;
    }

    static bool workflow_port_accepts_output(const OperationDefinition::Port &target,
                                             const OperationDefinition::Port &source)
    {
        const auto source_type = source.schema.value("type", std::string{});
        const auto target_type = target.schema.value("type", std::string{});
        if (source_type.empty() || target_type.empty()) return false;
        if (source_type == "table" || target_type == "table")
            return table_contracts_compatible(source.semantic_contract, target.semantic_contract,
                                              source_type, target_type);
        const bool source_is_dynamic_value = source.schema.value("x-streamfind-json-value", false);
        if (target.schema.value("x-streamfind-accept-scalar-conversion", false))
            return (source_type == "integer" || source_type == "real" || source_type == "number" ||
                    source_type == "boolean" || source_type == "string" || source_type == "path" ||
                    source_type == "json") &&
                   (!source.schema.value("x-streamfind-allow-structured-value", false) || source_type == "json");
        if (target.schema.value("x-streamfind-allow-any-array", false))
            return source_type == "array";
        const bool target_is_dynamic_value = target.schema.value("x-streamfind-json-value", false);
        const auto normalized_base_type = [](const std::string &type) {
            return type == "number" ? std::string("real") : type;
        };
        if (target_is_dynamic_value) {
            if (source_type != "json" && source_type != "object" && source_type != "array") return false;
            const bool source_is_structured = source_type == "array" || source_type == "object" ||
                (source_type == "json" && !source_is_dynamic_value);
            if (source_is_structured &&
                !target.schema.value("x-streamfind-allow-structured-value", false))
                return false;
            return source_is_dynamic_value || source_type == "boolean" ||
                   source_type == "integer" || source_type == "number" ||
                   source_type == "real" || source_type == "string" ||
                   source_type == "path" || source_type == "array" ||
                   source_type == "object" || source_type == "json";
        }
        if (target_type == "json" && target.semantic_contract == "json" && source_type == "json")
            return true;
        const bool typed_array_target = target_type == "array" &&
            (target.semantic_contract == "string_array" || target.semantic_contract == "integer_array" ||
             target.semantic_contract == "real_array" || target.semantic_contract == "boolean_array");
        if (!typed_array_target && !source.semantic_contract.empty() && !target.semantic_contract.empty() &&
            source.semantic_contract != target.semantic_contract)
            return false;
        if (normalized_base_type(source_type) == normalized_base_type(target_type)) {
            if (source_type != "array") return true;
            const auto source_items = source.schema.find("items");
            const auto target_items = target.schema.find("items");
            if (target_items == target.schema.end())
                return true;
            if (source_items == source.schema.end()) return false;
            if (!source_items->is_object() || !target_items->is_object()) return false;
            const auto compatible_items = [&](const auto &self, const Json &a, const Json &b) -> bool {
                if (!b.is_object() || !b.contains("type")) return true;
                if (!a.is_object() || !a.contains("type")) return false;
                const auto at = normalized_base_type(a.at("type").get<std::string>());
                const auto bt = normalized_base_type(b.at("type").get<std::string>());
                if (at != bt) return false;
                if (bt != "array" || !b.contains("items")) return true;
                return a.contains("items") && self(self, a.at("items"), b.at("items"));
            };
            return compatible_items(compatible_items, *source_items, *target_items);
        }
        return false;
    }

    void Workflow::validate(const OperationRegistry &registry, bool require_connected_inputs) const
    {
        // Names belong to the authored workflow, including its reusable definitions.
        // Count each definition once even when it is called more than once.
        std::map<std::string, std::string> declarations;
        const auto check_declaration = [&](const std::string &operation, const Json &parameters,
                                           const std::string &location) {
            const auto *registered = registry.find(operation);
            if (!registered || registered->definition().variable_action != "create") return;
            if (!parameters.is_object() || !parameters.contains("name") ||
                !parameters.at("name").is_string() || parameters.at("name").get<std::string>().empty())
                throw Error(ErrorCode::WorkflowValidation, "Variable declaration requires a name");
            const auto name = parameters.at("name").get<std::string>();
            if (!declarations.emplace(name, location).second)
                throw Error(ErrorCode::WorkflowValidation, "Duplicate variable name: " + name);
        };
        for (const auto &operation : operations)
            if (operation.scope_path.empty())
                check_declaration(operation.operation, operation.parameters.values, operation.id);
        for (const auto &graph : subgraphs) {
            if (!graph.contains("operations")) continue;
            for (const auto &operation : graph.at("operations"))
                check_declaration(operation.at("operation").get<std::string>(),
                                  operation.value("parameters", Json::object()),
                                  graph.value("id", std::string{}) + ":" + operation.at("id").dump());
        }
        if (!subgraphs.empty() || !subgraph_calls.empty() || !conditional_calls.empty() ||
            !control_connections.empty() || !for_each_calls.empty()) {
            auto normalized = expand_subgraphs(&registry);
            auto normalized_registry = registry;
            if (!normalized_registry.find("streamfind.internal.function_boundary")) {
                OperationDefinition boundary;
                boundary.id = "streamfind.internal.function_boundary";
                boundary.name = "Workflow function boundary";
                boundary.plugin = "core";
                boundary.cacheable = false;
                normalized_registry.register_operation(Operation(std::move(boundary)));
            }
            for (const auto &loop : normalized.for_each_runtime) {
                if (normalized_registry.find(loop.operation)) continue;
                OperationDefinition loop_definition;
                loop_definition.id = loop.operation;
                loop_definition.name = "Bounded for each";
                loop_definition.plugin = "core";
                loop_definition.cacheable = false;
                for (auto item = loop.input_schemas.begin(); item != loop.input_schemas.end(); ++item) {
                    const auto &schema = item.value();
                    const auto is_table = schema.value("type", std::string{}) == "table";
                    loop_definition.input_ports.push_back({item.key(),
                        schema.value("x-streamfind-semantic-contract", std::string{}), "one",
                        is_table ? std::vector<std::string>{"arrow-ipc-file"}
                                 : std::vector<std::string>{"json"}, false, schema});
                }
                for (auto item = loop.outputs.begin(); item != loop.outputs.end(); ++item) {
                    const auto schema = item.value().value("schema", Json::object());
                    const auto is_table = schema.value("type", std::string{}) == "table";
                    loop_definition.output_ports.push_back({item.key(),
                        schema.value("x-streamfind-semantic-contract", std::string{}), "one",
                        is_table ? std::vector<std::string>{"arrow-ipc-file"}
                                 : std::vector<std::string>{"json"}, false, schema});
                }
                normalized_registry.register_operation(Operation(std::move(loop_definition)));
            }
            if (!normalized.conditional_runtime.empty() &&
                !normalized_registry.find("streamfind.controls.if")) {
                OperationDefinition if_definition;
                if_definition.id = "streamfind.controls.if";
                if_definition.name = "If";
                if_definition.plugin = "core";
                if_definition.cacheable = false;
                normalized_registry.register_operation(Operation(std::move(if_definition)));
            }
            // The expander validates and normalizes execution edges. They are
            // removed from this data-port validation pass because they are not
            // artifact connections.
            normalized.control_connections = Json::array();
            normalized.validate(normalized_registry, require_connected_inputs);
            std::set<std::string> validated_definitions;
            for (const auto &definition : subgraphs) {
                const auto id = definition.value("id", std::string{});
                const auto version = definition.value("version", 0);
                const auto key = id + "\n" + std::to_string(version);
                if (!validated_definitions.insert(key).second) continue;
                Workflow probe = *this;
                probe.operations.clear();
                probe.connections.clear();
                probe.conditional_calls = Json::array();
                probe.control_connections = Json::array();
                probe.for_each_calls = Json::array();
                probe.subgraph_calls = Json::array({
                    Json{{"id", 1}, {"subgraph_id", id}, {"version", version}}});
                auto body = probe.expand_subgraphs(&registry, true);
                // Expansion already validated execution edges. Their runtime IDs are
                // strings, so do not feed them back into the authoring-graph expander.
                body.control_connections = Json::array();
                body.validate(normalized_registry, false);
            }
            return;
        }
        if (schema_version != 3)
            throw Error(ErrorCode::SchemaMismatch,
                        "Unsupported workflow schema version: " + std::to_string(schema_version));
        if (workflow_id.empty() || version < 1 || definition_revision < 1)
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow metadata requires workflow_id and positive version and definition_revision values");
        if (!metadata.is_object())
            throw Error(ErrorCode::WorkflowValidation, "Workflow metadata must be an object");
        const auto require_metadata_text = [&](const char *key) {
            const auto value = metadata.find(key);
            if (value == metadata.end() || !value->is_string() || value->get<std::string>().empty())
                throw Error(ErrorCode::WorkflowValidation,
                            std::string("Workflow metadata requires a non-empty ") + key);
        };
        require_metadata_text("name");
        require_metadata_text("description");

        Json annotation_bindings = Json::array();
        if (metadata.contains("workflow_annotations")) {
            const auto &annotations = metadata.at("workflow_annotations");
            if (!annotations.is_object() || !annotations.contains("version") ||
                !annotations.at("version").is_number_integer() || annotations.at("version") != 1 ||
                !annotations.contains("bindings") || !annotations.at("bindings").is_array())
                throw Error(ErrorCode::WorkflowValidation,
                            "workflow_annotations requires version 1 and a bindings array");
            for (auto item = annotations.begin(); item != annotations.end(); ++item)
                if (item.key() != "version" && item.key() != "bindings")
                    throw Error(ErrorCode::WorkflowValidation,
                                "Unknown workflow_annotations field: " + item.key());
            annotation_bindings = annotations.at("bindings");
            std::set<std::string> selectors;
            for (const auto &binding : annotation_bindings) {
                if (!binding.is_object() || !binding.contains("selector") ||
                    !binding.contains("meaning") || !binding.contains("source") ||
                    !binding.contains("usage"))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Each workflow annotation requires selector, meaning, source, and usage");
                for (auto item = binding.begin(); item != binding.end(); ++item)
                    if (item.key() != "selector" && item.key() != "meaning" &&
                        item.key() != "unit" && item.key() != "source" && item.key() != "usage" &&
                        item.key() != "title" && item.key() != "description")
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Unknown workflow annotation field: " + item.key());

                bool has_annotation_value = false;
                for (const auto *field : {"title", "description"})
                    if (binding.contains(field)) {
                        if (!binding.at(field).is_string() || binding.at(field).get<std::string>().empty())
                            throw Error(ErrorCode::WorkflowValidation,
                                        std::string("Workflow annotation ") + field + " must be a non-empty string");
                        has_annotation_value = true;
                    }

                const auto &selector = binding.at("selector");
                if (!selector.is_object() || !selector.contains("node_id") ||
                    !selector.at("node_id").is_number_integer() ||
                    selector.at("node_id").get<std::int64_t>() < 1 ||
                    !selector.contains("port") || !selector.at("port").is_string() ||
                    selector.at("port").get<std::string>().empty())
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation selector requires a positive node_id and non-empty port");
                const bool selects_column = selector.contains("column");
                const bool selects_axis = selector.contains("axis");
                if (selects_column && selects_axis)
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation selector cannot contain both column and axis");
                for (auto item = selector.begin(); item != selector.end(); ++item) {
                    if (item.key() != "node_id" && item.key() != "port" &&
                        item.key() != "column" && item.key() != "axis")
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Unknown workflow annotation selector field: " + item.key());
                    if (item.key() == "column" || item.key() == "axis")
                        if (!item.value().is_string() || item.value().get<std::string>().empty())
                            throw Error(ErrorCode::WorkflowValidation,
                                        "Workflow annotation column and axis selectors must be non-empty strings");
                }

                if (binding.contains("meaning")) {
                    const auto &meaning = binding.at("meaning");
                    if (!meaning.is_object() || !meaning.contains("id") ||
                        !meaning.at("id").is_string() || meaning.at("id").get<std::string>().empty() ||
                        !meaning.contains("label") || !meaning.at("label").is_string() ||
                        meaning.at("label").get<std::string>().empty())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Workflow annotation meaning requires non-empty id and label");
                    for (auto item = meaning.begin(); item != meaning.end(); ++item)
                        if (item.key() != "id" && item.key() != "label" &&
                            item.key() != "description" && item.key() != "quantity_kind" &&
                            item.key() != "vocabulary_id")
                            throw Error(ErrorCode::WorkflowValidation,
                                        "Unknown workflow annotation meaning field: " + item.key());
                    for (const auto *field : {"description", "quantity_kind", "vocabulary_id"})
                        if (meaning.contains(field) &&
                            (!meaning.at(field).is_string() || meaning.at(field).get<std::string>().empty()))
                            throw Error(ErrorCode::WorkflowValidation,
                                        std::string("Workflow annotation meaning ") + field + " must be a non-empty string");
                    has_annotation_value = true;
                }

                if (binding.contains("unit")) {
                    const auto &unit = binding.at("unit");
                    if (!unit.is_object() || !unit.contains("system") ||
                        !unit.at("system").is_string() || unit.at("system").get<std::string>().empty() ||
                        !unit.contains("code") || !unit.at("code").is_string() ||
                        unit.at("code").get<std::string>().empty() || unit.size() != 2)
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Workflow annotation unit requires non-empty system and code");
                    has_annotation_value = true;
                }
                if (!has_annotation_value)
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation must declare title, description, meaning, or unit");
                const auto source = binding.at("source");
                if (!source.is_string() ||
                    (source != "workflow_author" && source != "file_metadata" && source != "derived"))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation source must be workflow_author, file_metadata, or derived");
                const auto usage = binding.at("usage");
                if (!usage.is_string() || (usage != "descriptive" && usage != "computational"))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation usage must be descriptive or computational");
                if (!selectors.insert(selector.dump()).second)
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation selectors must be unique");
            }
        }

        if (operations.empty() && connections.empty()) {
            if (!annotation_bindings.empty())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow annotation selector references an operation in an empty workflow");
            return;
        }

        std::set<std::string> operation_ids;
        std::map<std::string, const OperationDefinition *> definitions;
        std::map<std::string, std::set<std::string>> connected_inputs;
        std::map<std::string, std::size_t> connected_route_counts;
        std::set<std::string> connected_connection_keys;
        std::map<std::string, std::vector<std::string>> outgoing;
        std::map<std::string, std::size_t> indegree;
        for (const auto &operation : operations) {
            if (operation.id.empty() || !operation_ids.insert(operation.id).second)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow operation ids must be unique and non-empty");
            const auto *registered = registry.find(operation.operation);
            if (!registered)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow operation is unavailable in the current installation: " + operation.operation);
            const auto &definition = registered->definition();
            try {
                auto parameters = definition.parameters;
                for (auto parameter = parameters.definitions.begin();
                     parameter != parameters.definitions.end();) {
                    const auto binding = "parameter:" + parameter->name;
                    const bool is_bound = std::any_of(connections.begin(), connections.end(),
                        [&](const WorkflowConnection &connection) {
                            return connection.target_operation == operation.id &&
                                   connection.target_port == binding;
                        }) || (operation.inputs.contains("$streamfind_boundary_parameters") &&
                               operation.inputs.at("$streamfind_boundary_parameters").is_array() &&
                               std::find(operation.inputs.at("$streamfind_boundary_parameters").begin(),
                                         operation.inputs.at("$streamfind_boundary_parameters").end(),
                                         Json(parameter->name)) !=
                                   operation.inputs.at("$streamfind_boundary_parameters").end());
                    if (is_bound && !operation.parameters.values.contains(parameter->name)) {
                        parameter = parameters.definitions.erase(parameter);
                    } else {
                        ++parameter;
                    }
                }
                static_cast<void>(parameters.resolve_and_validate(operation.parameters.values));
            } catch (const std::exception &error) {
                throw Error(ErrorCode::WorkflowValidation,
                            "Invalid parameters for workflow operation " + operation.id + ": " + error.what());
            }
            definitions.emplace(operation.id, &definition);
            indegree.emplace(operation.id, 0);
        }
        for (const auto &binding : annotation_bindings) {
            const auto &selector = binding.at("selector");
            const auto node_id = std::to_string(selector.at("node_id").get<std::int64_t>());
            const auto definition = definitions.find(node_id);
            if (definition == definitions.end())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow annotation references unknown node " + node_id);
            const auto port_id = selector.at("port").get<std::string>();
            const auto port = std::find_if(definition->second->output_ports.begin(),
                definition->second->output_ports.end(), [&](const auto &candidate) {
                    return candidate.id == port_id;
                });
            if (port == definition->second->output_ports.end())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow annotation references unknown output port " + port_id +
                                " on node " + node_id);
            if (selector.contains("column")) {
                if (port->schema.value("type", "") != "table")
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation column selector requires a table output port");
                const auto properties = port->schema.value("properties", Json::object());
                if (properties.is_object() && !properties.empty() &&
                    !properties.contains(selector.at("column").get<std::string>()))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation references unknown table column " +
                                    selector.at("column").get<std::string>());
                if (properties.empty() &&
                    !port->schema.value("x-streamfind-dynamic-schema", false))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation column cannot be validated against an undeclared schema");
            }
            if (selector.contains("axis")) {
                if (port->schema.value("type", "") != "array")
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation axis selector requires an array output port");
                const auto axes = port->schema.value("x-streamfind-axes", Json::array());
                const auto axis_id = selector.at("axis").get<std::string>();
                const bool found_axis = axes.is_array() && std::any_of(axes.begin(), axes.end(),
                    [&](const Json &axis) {
                        return axis.is_object() && axis.value("id", std::string{}) == axis_id;
                    });
                if (!found_axis)
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation references an undeclared array axis " + axis_id);
            }
        }
        for (const auto &connection : connections) {
            const auto source = definitions.find(connection.source_operation);
            const auto target = definitions.find(connection.target_operation);
            if (source == definitions.end() || target == definitions.end())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection references an unknown operation instance");
            const auto source_port = std::find_if(
                source->second->output_ports.begin(), source->second->output_ports.end(),
                [&](const auto &port) { return port.id == connection.source_port; });
            if (source_port == source->second->output_ports.end())
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection references unknown output port " + connection.source_port +
                            " on " + connection.source_operation);
            const auto input_port = std::find_if(
                target->second->input_ports.begin(), target->second->input_ports.end(),
                [&](const auto &port) { return port.id == connection.target_port; });
            const auto target_parameter = std::find_if(
                target->second->parameters.definitions.begin(),
                target->second->parameters.definitions.end(), [&](const auto &parameter) {
                    return "parameter:" + parameter.name == connection.target_port;
                });
            const bool parameter_binding = connection.target_port.rfind("parameter:", 0) == 0 &&
                target_parameter != target->second->parameters.definitions.end();
            if (input_port == target->second->input_ports.end() && !parameter_binding)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection references unknown input port " + connection.target_port +
                            " on " + connection.target_operation);
            const auto target_key = connection.target_operation + "\n" + connection.target_port;
            const auto connection_key = target_key + "\n" + connection.source_operation + "\n" +
                connection.source_port;
            if (!connected_connection_keys.insert(connection_key).second)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow contains a duplicate connection to " + connection.target_operation +
                            "." + connection.target_port);
            auto &connection_count = connected_route_counts[target_key];
            const bool accepts_many = input_port != target->second->input_ports.end() &&
                input_port->cardinality == "many";
            if (connection_count > 0 && !accepts_many)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow target port has more than one connection: " + connection.target_operation +
                            "." + connection.target_port);
            ++connection_count;
            connected_inputs[connection.target_operation].insert(connection.target_port);
            if (input_port != target->second->input_ports.end() &&
                !workflow_port_accepts_output(*input_port, *source_port))
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection has incompatible contracts: " + connection.source_port +
                            " -> " + connection.target_port);
            if (parameter_binding &&
                !workflow_parameter_accepts_output(target_parameter->type.kind, source_port->schema))
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection has an incompatible value type: " +
                            connection.source_port + " -> " + connection.target_port);
            if (parameter_binding && target_parameter->type.kind != ParameterType::table &&
                !target_parameter->semantic_contract.empty() &&
                source_port->semantic_contract != target_parameter->semantic_contract)
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow connection has incompatible contracts: " + connection.source_port +
                            " -> " + connection.target_port);
            outgoing[connection.source_operation].push_back(connection.target_operation);
            ++indegree[connection.target_operation];
        }
        for (const auto &dependency : execution_dependencies) {
            if (!operation_ids.contains(dependency.source_operation) ||
                !operation_ids.contains(dependency.target_operation))
                throw Error(ErrorCode::WorkflowValidation,
                            "Workflow control dependency references an unknown operation instance");
            outgoing[dependency.source_operation].push_back(dependency.target_operation);
            ++indegree[dependency.target_operation];
        }
        for (const auto &[operation_id, definition] : definitions)
            for (const auto &port : definition->input_ports)
                if (require_connected_inputs && !port.optional && !connected_inputs[operation_id].contains(port.id))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Required workflow input is not connected: " + operation_id + "." + port.id);
        std::vector<std::string> ready;
        for (const auto &[id, degree] : indegree) if (degree == 0) ready.push_back(id);
        std::size_t visited = 0;
        for (std::size_t index = 0; index < ready.size(); ++index) {
            ++visited;
            for (const auto &target : outgoing[ready[index]])
                if (--indegree[target] == 0) ready.push_back(target);
        }
        if (visited != operations.size())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation connections contain a cycle");
    }

    Json Workflow::effective_annotations_for_output(int node_id, const std::string &port,
                                                    const Json &resolved_schema,
                                                    const Json &artifact) const
    {
        const auto declared = metadata.find("workflow_annotations");
        if (declared == metadata.end()) return Json();
        if (node_id < 1 || port.empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Effective workflow annotations require a positive node ID and output port");

        Json selected = Json::array();
        for (const auto &binding : declared->at("bindings")) {
            const auto &selector = binding.at("selector");
            if (selector.at("node_id").get<int>() != node_id ||
                selector.at("port").get<std::string>() != port)
                continue;
            if (selector.contains("column")) {
                const auto column = selector.at("column").get<std::string>();
                if (!resolved_schema.is_array() ||
                    std::none_of(resolved_schema.begin(), resolved_schema.end(), [&](const Json &field) {
                        return field.is_object() && field.value("name", std::string{}) == column;
                    }))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation column is absent from the resolved output schema: " + column);
            }
            if (selector.contains("axis")) {
                const auto axis = selector.at("axis").get<std::string>();
                const auto axes = artifact.value("axes", Json::array());
                if (!axes.is_array() ||
                    std::none_of(axes.begin(), axes.end(), [&](const Json &value) {
                        return value.is_object() && value.value("id", std::string{}) == axis;
                    }))
                    throw Error(ErrorCode::WorkflowValidation,
                                "Workflow annotation axis is absent from the resolved output artifact: " + axis);
            }
            selected.push_back(binding);
        }
        if (selected.empty()) return Json();
        return Json{{"schema_version", 1},
                    {"workflow_id", workflow_id},
                    {"workflow_version", version},
                    {"definition_revision", definition_revision},
                    {"bindings", std::move(selected)}};
    }

    Json Workflow::to_json() const
    {
        Json serialized_metadata = metadata;
        serialized_metadata["schema_version"] = schema_version;
        serialized_metadata["workflow_id"] = workflow_id;
        serialized_metadata["version"] = version;
        serialized_metadata["definition_revision"] = definition_revision;
        Json output = {{"metadata", std::move(serialized_metadata)},
                       {"operations", Json::array()}, {"connections", Json::array()}};
        for (const auto &operation : operations)
            output["operations"].push_back(operation.to_json());
        for (const auto &connection : connections)
            output["connections"].push_back(connection.to_json());
        if (!subgraphs.empty()) output["subgraphs"] = subgraphs;
        if (!subgraph_calls.empty()) output["subgraph_calls"] = subgraph_calls;
        if (!conditional_calls.empty()) output["conditional_calls"] = conditional_calls;
        if (!control_connections.empty()) output["control_connections"] = control_connections;
        if (!for_each_calls.empty()) output["for_each_calls"] = for_each_calls;
        return output;
    }

    bool Method::implemented() const noexcept {
        return static_cast<bool>(executor_) || static_cast<bool>(context_executor_);
    }

    Workflow Workflow::from_json(const Json &value)
    {
        Workflow workflow;
        if (!value.is_object())
            throw Error(ErrorCode::WorkflowValidation, "Workflow must be an operation graph object");
        for (auto item = value.begin(); item != value.end(); ++item)
            if (item.key() != "metadata" && item.key() != "operations" && item.key() != "connections" &&
                item.key() != "subgraphs" && item.key() != "subgraph_calls" &&
                item.key() != "conditional_calls" && item.key() != "control_connections" &&
                item.key() != "for_each_calls")
                throw Error(ErrorCode::SchemaMismatch,
                            "Workflow root field must be metadata, operations, connections, subgraphs, subgraph_calls, conditional_calls, control_connections, or for_each_calls: " + item.key());
        if (!value.contains("metadata") || !value.at("metadata").is_object())
            throw Error(ErrorCode::WorkflowValidation, "Workflow metadata must be an object");
        workflow.metadata = value.at("metadata");
        const auto require_integer = [&](const char *key) {
            const auto field = workflow.metadata.find(key);
            if (field == workflow.metadata.end() || !field->is_number_integer())
                throw Error(ErrorCode::SchemaMismatch,
                            std::string("Workflow metadata requires integer ") + key);
        };
        require_integer("schema_version");
        require_integer("version");
        require_integer("definition_revision");
        const auto workflow_id = workflow.metadata.find("workflow_id");
        if (workflow_id == workflow.metadata.end() || !workflow_id->is_string() ||
            workflow_id->get<std::string>().empty())
            throw Error(ErrorCode::SchemaMismatch,
                        "Workflow metadata requires a non-empty workflow_id");
        if (workflow.metadata.at("schema_version").get<int>() != 3)
            throw Error(ErrorCode::SchemaMismatch, "Workflow requires metadata.schema_version 3");
        workflow.schema_version = workflow.metadata.at("schema_version").get<int>();
        workflow.workflow_id = workflow_id->get<std::string>();
        workflow.version = workflow.metadata.at("version").get<int>();
        workflow.definition_revision = workflow.metadata.at("definition_revision").get<int>();
        for (const auto *key : {"schema_version", "workflow_id", "version", "definition_revision"})
            workflow.metadata.erase(key);
        if (workflow.version < 1)
            throw Error(ErrorCode::SchemaMismatch, "Workflow version must be a positive integer");
        if (workflow.definition_revision < 1)
            throw Error(ErrorCode::SchemaMismatch, "Workflow definition_revision must be a positive integer");
        if (!workflow.metadata.contains("name") || !workflow.metadata.at("name").is_string() ||
            workflow.metadata.at("name").get<std::string>().empty())
            throw Error(ErrorCode::WorkflowValidation, "Workflow metadata requires a non-empty name");
        if (!workflow.metadata.contains("description") || !workflow.metadata.at("description").is_string() ||
            workflow.metadata.at("description").get<std::string>().empty())
            throw Error(ErrorCode::WorkflowValidation, "Workflow metadata requires a non-empty description");

        if (!value.contains("operations") || !value.at("operations").is_array())
            throw Error(ErrorCode::WorkflowValidation, "Workflow operations must be an array");
        for (const auto &item : value.at("operations"))
            workflow.operations.push_back(WorkflowOperation::from_json(item));
        if (!value.contains("connections") || !value.at("connections").is_array())
            throw Error(ErrorCode::WorkflowValidation, "Workflow connections must be an array");
        for (const auto &item : value.at("connections"))
            workflow.connections.push_back(WorkflowConnection::from_json(item));
        workflow.subgraphs = value.value("subgraphs", Json::array());
        workflow.subgraph_calls = value.value("subgraph_calls", Json::array());
        workflow.conditional_calls = value.value("conditional_calls", Json::array());
        workflow.control_connections = value.value("control_connections", Json::array());
        workflow.for_each_calls = value.value("for_each_calls", Json::array());
        if (!workflow.subgraphs.is_array() || !workflow.subgraph_calls.is_array() ||
            !workflow.conditional_calls.is_array() || !workflow.control_connections.is_array() ||
            !workflow.for_each_calls.is_array())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow subgraphs, subgraph_calls, conditional_calls, control_connections, and for_each_calls must be arrays");
        return workflow;
    }

    struct Project::Impl
    {
        ProjectOptions options;
        ProjectInfo info;
        Workflow workflow;
        mutable std::mutex mutex;
        mutable std::mutex workflow_execution_mutex;
        // The database instance stays open for the project lifetime. Each
        // Connection owns its own DuckDB connection.
        mutable duckdb_database database{nullptr};
        ~Impl() { if (database) duckdb_close(&database); }
        bool closed{false};
        Project::OperationLogCallback operation_log_callback;
        Project::OperationEventCallback operation_event_callback;
        ResultCacheLookup result_cache_lookup;
        WorkflowInputResolver workflow_input_resolver;
        WorkflowResultPayloadResolver workflow_result_payload_resolver;
        std::string active_operation_id;
    };

    // DuckDB requires a shared instance cache when the same file is opened
    // more than once in a process.
    static duckdb_instance_cache project_instance_cache()
    {
        struct Cache
        {
            duckdb_instance_cache handle{duckdb_create_instance_cache()};
            ~Cache() { if (handle) duckdb_destroy_instance_cache(&handle); }
        };
        static Cache cache;
        if (!cache.handle) throw Error(ErrorCode::DatabaseError, "create DuckDB instance cache failed");
        return cache.handle;
    }

    class Connection
    {
    public:
        Connection(const Project::Impl &impl)
        {
            if (impl.database) {
                if (duckdb_connect(impl.database, &connection_) != DuckDBSuccess)
                    throw Error(ErrorCode::DatabaseError, "connect DuckDB database failed");
                return;
            }
            duckdb_config config = nullptr;
            if (duckdb_create_config(&config) == DuckDBError)
            {
                throw Error(ErrorCode::DatabaseError, "create DuckDB config failed");
            }
            char *error = nullptr;
            if (duckdb_get_or_create_from_cache(project_instance_cache(),
                    impl.options.database_path.string().c_str(), &impl.database, config, &error) != DuckDBSuccess)
            {
                const std::string message = error ? error : "open DuckDB database failed";
                if (error)
                    duckdb_free(error);
                duckdb_destroy_config(&config);
                throw Error(ErrorCode::DatabaseError, message);
            }
            duckdb_destroy_config(&config);
            if (duckdb_connect(impl.database, &connection_) != DuckDBSuccess)
            {
                duckdb_close(&impl.database);
                throw Error(ErrorCode::DatabaseError, "connect DuckDB database failed");
            }
        }
        ~Connection()
        {
            if (connection_)
                duckdb_disconnect(&connection_);
        }
        duckdb_connection get() const noexcept { return connection_; }

    private:
        duckdb_connection connection_{nullptr};
    };

    void ensure_active(const Project::Impl &impl)
    {
        if (impl.closed)
            throw Error(ErrorCode::InvalidArgument, "Project is closed");
    }

    std::vector<std::string> workflow_plugins(const Json &workflow)
    {
        if (!workflow.is_object()) return {};
        std::set<std::string> plugins;
        for (const auto &operation : workflow.value("operations", Json::array()))
        {
            const auto operation_id = operation.value("operation", "");
            if (const auto owner = catalogue::operation_owner(operation_id)) {
                plugins.insert(owner->first);
                continue;
            }
            const auto separator = operation_id.find('.');
            if (separator != std::string::npos && separator > 0)
                plugins.insert(operation_id.substr(0, separator));
        }
        return {plugins.begin(), plugins.end()};
    }

    ProjectInfo read_info(duckdb_connection connection)
    {
        ProjectInfo info;
        prepared(connection, "SELECT workflow, schema_version, framework_version, created_at, result_store_id FROM PROJECT LIMIT 1", "read PROJECT row", [](Statement) {}, [&](duckdb_result &result)
                 {
                 if (duckdb_row_count(&result) == 0) throw Error(ErrorCode::ProjectNotFound, "Project row not found");
                 info.plugins = workflow_plugins(parse_json(value_string(result, 0, 0), "PROJECT workflow"));
                 info.schema_version = duckdb_value_int32(&result, 1, 0);
                 info.framework_version = value_string(result, 2, 0);
                 info.created_at = value_string(result, 3, 0);
                 info.result_store_id = value_string(result, 4, 0); });
        return info;
    }

    void audit(duckdb_connection connection, const std::string &operation,
               const std::string &object, const Json &details)
    {
        prepared(connection, "INSERT INTO AUDIT_TRAIL (operation_type, object_type, operation_details) VALUES (?, ?, ?)", "write audit trail", [&](Statement statement)
                 {
                 bind_text(statement, 1, operation);
                 bind_text(statement, 2, object);
                 bind_text(statement, 3, json_text(details)); }, [](duckdb_result &) {});
    }

    Project project_from_options(const ProjectOptions &options, bool creating)
    {
        if (options.database_path.empty())
            throw Error(ErrorCode::InvalidArgument, "Project database path is required");
        const bool exists = options.database_path != ":memory:" && std::filesystem::exists(options.database_path);
        if (!creating && !exists)
            throw Error(ErrorCode::ProjectNotFound, "Project database does not exist");
        if (!exists && options.database_path != ":memory:")
        {
            const auto parent = options.database_path.parent_path();
            if (!parent.empty())
                std::filesystem::create_directories(parent);
        }
        auto impl = std::make_shared<Project::Impl>();
        impl->options = options;
        Connection connection(*impl);
        if (creating) {
            duckdb_result table_count_result{};
            if (duckdb_query(connection.get(),
                    "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = 'main'",
                    &table_count_result) == DuckDBError) {
                const auto message = db_error(table_count_result);
                duckdb_destroy_result(&table_count_result);
                throw Error(ErrorCode::DatabaseError, "inspect existing DuckDB objects: " + message);
            }
            ResultGuard table_count_guard(table_count_result);
            if (duckdb_value_int64(&table_count_result, 0, 0) != 0)
                throw Error(ErrorCode::ProjectAlreadyExists,
                    "refusing to create a streamfind project in a DuckDB file that already contains objects");
            create_schema(connection.get());
            query(connection.get(),
                "INSERT INTO PROJECT_CONFIGURATION (singleton, configuration_schema_version, configuration_revision, settings) "
                "VALUES (TRUE, 2, 1, '{\"scheduler\":{\"enabled\":false,\"execution_mode\":\"detailed\",\"trigger\":{\"type\":\"interval\",\"seconds\":300}}}'::JSON)",
                "initialize PROJECT_CONFIGURATION");
        } else {
            detail::validate_project_schema(connection.get());
        }
        const idx_t existing_projects = project_row_count(connection.get());
        if (!creating && existing_projects != 1)
            throw Error(ErrorCode::SchemaMismatch, "project database must contain exactly one PROJECT row");
        if (creating && existing_projects != 0)
            throw Error(ErrorCode::ProjectAlreadyExists, "DuckDB file already contains a project");
        if (creating)
        {
            const auto workflow_metadata = options.workflow_metadata.is_null()
                ? Json::object() : options.workflow_metadata;
            Json initial_metadata = workflow_metadata;
            if (!initial_metadata.contains("name")) initial_metadata["name"] = "Untitled workflow";
            if (!initial_metadata.contains("description"))
                initial_metadata["description"] = "Describe the purpose of this workflow.";
            initial_metadata["schema_version"] = 3;
            initial_metadata["workflow_id"] = "workflow";
            initial_metadata["version"] = 1;
            initial_metadata["definition_revision"] = 1;
            Json initial_workflow = {{"metadata", std::move(initial_metadata)},
                                     {"operations", Json::array()}, {"connections", Json::array()}};
            initial_workflow = Workflow::from_json(initial_workflow).to_json();
            const auto result_store_id = options.result_store_id.empty()
                ? generated_project_store_id() : options.result_store_id;
            prepared(connection.get(), "INSERT INTO PROJECT (workflow, result_store_id) VALUES (?, ?)", "create PROJECT row", [&](Statement statement)
                     { bind_text(statement, 1, json_text(initial_workflow)); bind_text(statement, 2, result_store_id); }, [](duckdb_result &) {});
        }
        impl->info = read_info(connection.get());
        if (!creating && !options.result_store_id.empty() && impl->info.result_store_id != options.result_store_id)
            throw Error(ErrorCode::SchemaMismatch,
                "streamfind project and result store do not belong to the same .sf container; "
                "the project was not modified. Verify project.duckdb and data/store.json in " + options.database_path.parent_path().string());
        prepared(connection.get(), "SELECT workflow FROM PROJECT LIMIT 1", "read workflow", [&](Statement) {}, [&](duckdb_result &result)
                 {
                 if (duckdb_row_count(&result))
                     impl->workflow = Workflow::from_json(parse_json(value_string(result, 0, 0), "workflow")); });
        audit(connection.get(), creating ? "create" : "open", "project", Json::object());
        if (!creating) {
            try {
                query(connection.get(), "BEGIN TRANSACTION", "begin workflow recovery");
                query(connection.get(),
                    "UPDATE PROJECT_RUN_HISTORY SET outcome = 'interrupted', finished_at = CURRENT_TIMESTAMP, "
                    "redacted_error = 'Workflow execution did not complete successfully.' WHERE launch_id IN ("
                    "SELECT json_extract_string(progress, '$.launch_id') FROM WORKFLOW_EXECUTION "
                    "WHERE status IN ('queued', 'running', 'cancelling')) "
                    "AND outcome IN ('queued', 'running', 'cancelling')", "recover workflow run history");
                query(connection.get(),
                    "UPDATE PROJECT_SCHEDULE_STATE SET active_occurrence_id = NULL, lifecycle = 'suspended', "
                    "last_diagnostic = 'Workflow execution did not complete successfully.', updated_at = CURRENT_TIMESTAMP "
                    "WHERE active_occurrence_id IN (SELECT o.schedule_id || ':' || CAST(o.generation AS VARCHAR) || ':' || o.occurrence_key "
                    "FROM PROJECT_SCHEDULE_OCCURRENCE o WHERE o.active_launch_id IN ("
                    "SELECT json_extract_string(progress, '$.launch_id') FROM WORKFLOW_EXECUTION "
                    "WHERE status IN ('queued', 'running', 'cancelling'))) ", "recover schedule state");
                query(connection.get(),
                    "UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = 'interrupted', active_launch_id = NULL, "
                    "updated_at = CURRENT_TIMESTAMP WHERE active_launch_id IN ("
                    "SELECT json_extract_string(progress, '$.launch_id') FROM WORKFLOW_EXECUTION "
                    "WHERE status IN ('queued', 'running', 'cancelling'))", "recover schedule occurrences");
                query(connection.get(),
                    "UPDATE WORKFLOW_EXECUTION SET status = 'interrupted', completed_at = CURRENT_TIMESTAMP, "
                    "updated_at = CURRENT_TIMESTAMP WHERE status IN ('queued', 'running', 'cancelling')",
                    "recover workflow executions");
                query(connection.get(), "COMMIT", "commit workflow recovery");
            } catch (...) {
                try { query(connection.get(), "ROLLBACK", "rollback workflow recovery"); } catch (...) {}
                throw;
            }
        }
        return Project(std::move(impl));
    }

    Project Project::create(const ProjectOptions &options) { return project_from_options(options, true); }
    Project Project::open(const ProjectOptions &options) { return project_from_options(options, false); }

    Project::Project(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

    Project::Project(Project &&other) noexcept = default;
    Project &Project::operator=(Project &&other) noexcept = default;
    Project::~Project() { close(); }

    const ProjectInfo &Project::info() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        return impl_->info;
    }

    const std::filesystem::path &Project::get_database_path() const noexcept { return impl_->options.database_path; }

    std::vector<std::string> Project::get_plugins() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        return impl_->info.plugins;
    }

    void Project::validate() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        detail::validate_project_schema(connection.get());
        query(connection.get(), "SELECT workflow, schema_version, framework_version FROM PROJECT LIMIT 0", "validate PROJECT schema");
        query(connection.get(), "SELECT singleton, configuration_schema_version, configuration_revision, settings FROM PROJECT_CONFIGURATION LIMIT 0", "validate PROJECT_CONFIGURATION schema");
        query(connection.get(), "SELECT schedule_id, generation, definition, lifecycle, interval_anchor, next_due, retry_count, active_occurrence_id, last_diagnostic, updated_at FROM PROJECT_SCHEDULE_STATE LIMIT 0", "validate PROJECT_SCHEDULE_STATE schema");
        query(connection.get(), "SELECT schedule_id, generation, occurrence_key, due_at, status, attempt, active_launch_id, created_at, updated_at FROM PROJECT_SCHEDULE_OCCURRENCE LIMIT 0", "validate PROJECT_SCHEDULE_OCCURRENCE schema");
        query(connection.get(), "SELECT launch_id, schedule_id, generation, occurrence_key, attempt, workflow_id, workflow_revision, trigger_kind, execution_mode, started_at, finished_at, outcome, redacted_error, created_at FROM PROJECT_RUN_HISTORY LIMIT 0", "validate PROJECT_RUN_HISTORY schema");
        read_info(connection.get());

        query(connection.get(), "SELECT operation_type, object_type, operation_details, created_at FROM AUDIT_TRAIL LIMIT 0", "validate AUDIT_TRAIL schema");
        query(connection.get(), "SELECT revision, workflow, created_at FROM WORKFLOW_REVISION LIMIT 0", "validate WORKFLOW_REVISION schema");
        query(connection.get(), "SELECT workflow_revision, launch_snapshot, status, progress, result_reference, started_at, completed_at, error, created_at, updated_at FROM WORKFLOW_EXECUTION LIMIT 0", "validate WORKFLOW_EXECUTION schema");
        query(connection.get(), "SELECT workflow_revision, step_index, operation, parameters, parameter_hash, cache_key, status, progress, result_reference, error_code, error_message, started_at, completed_at, updated_at FROM WORKFLOW_EXECUTION_STEP LIMIT 0", "validate WORKFLOW_EXECUTION_STEP schema");
    }

    Json Project::get_configuration() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        Json configuration;
        std::int64_t revision = 0;
        prepared(connection.get(),
                 "SELECT configuration_schema_version, configuration_revision, settings FROM PROJECT_CONFIGURATION WHERE singleton = TRUE",
                 "read project configuration", [](Statement) {},
                 [&](duckdb_result &result) {
                     if (duckdb_row_count(&result) != 1)
                         throw Error(ErrorCode::SchemaMismatch, "project configuration row is missing");
                     configuration = parse_json(value_string(result, 2, 0), "project configuration");
                     const auto schema_version = duckdb_value_int32(&result, 0, 0);
                     if (schema_version != 2)
                         throw Error(ErrorCode::SchemaMismatch,
                                     "unsupported project configuration schema version " + std::to_string(schema_version));
                     configuration["configuration_schema_version"] = schema_version;
                     revision = duckdb_value_int64(&result, 1, 0);
                 });
        configuration["configuration_revision"] = revision;
        return configuration;
    }

    Json Project::set_configuration(Json configuration, std::int64_t expected_revision)
    {
        if (!configuration.is_object() || !configuration.contains("scheduler") ||
            !configuration.at("scheduler").is_object() ||
            !configuration.at("scheduler").contains("enabled") ||
            !configuration.at("scheduler").at("enabled").is_boolean() ||
            !configuration.at("scheduler").contains("execution_mode") ||
            !configuration.at("scheduler").at("execution_mode").is_string() ||
            !configuration.at("scheduler").contains("trigger") ||
            !configuration.at("scheduler").at("trigger").is_object())
            throw Error(ErrorCode::InvalidArgument,
                        "scheduler settings require enabled, execution_mode, and trigger");
        configuration.erase("configuration_revision");
        const auto schema_version = configuration.value("configuration_schema_version", 2);
        if (schema_version != 2)
            throw Error(ErrorCode::InvalidArgument, "unsupported project configuration schema version");
        configuration["configuration_schema_version"] = schema_version;

        const auto reject_unknown = [](const Json &object, const std::set<std::string> &allowed,
                                       const std::string &context) {
            for (auto it = object.begin(); it != object.end(); ++it)
                if (!allowed.contains(it.key()))
                    throw Error(ErrorCode::InvalidArgument, context + " contains unsupported field '" + it.key() + "'");
        };
        reject_unknown(configuration, {"configuration_schema_version", "scheduler"}, "project configuration");
        const auto &scheduler = configuration.at("scheduler");
        reject_unknown(scheduler, {"enabled", "execution_mode", "trigger", "retry_policy"}, "scheduler settings");
        const auto validate_retry_policy = [&](const Json &policy, const std::string &context) {
            if (!policy.is_object() || !policy.contains("max_retries") || !policy.at("max_retries").is_number_integer() ||
                policy.at("max_retries").get<std::int64_t>() < 0 || !policy.contains("retry_delay_seconds") ||
                !policy.at("retry_delay_seconds").is_number_integer() || policy.at("retry_delay_seconds").get<std::int64_t>() <= 0)
                throw Error(ErrorCode::InvalidArgument, context + " requires max_retries >= 0 and retry_delay_seconds > 0");
            reject_unknown(policy, {"max_retries", "retry_delay_seconds"}, context);
        };
        if (scheduler.at("execution_mode") != "detailed" && scheduler.at("execution_mode") != "pipeline")
            throw Error(ErrorCode::InvalidArgument, "execution_mode must be detailed or pipeline");
        const auto &trigger = scheduler.at("trigger");
        if (!trigger.contains("type") || !trigger.at("type").is_string())
            throw Error(ErrorCode::InvalidArgument, "scheduler trigger requires a type");
        const auto trigger_type = trigger.at("type").get<std::string>();
        if (trigger_type == "interval") {
            if (!trigger.contains("seconds") || !trigger.at("seconds").is_number_integer() || trigger.at("seconds").get<std::int64_t>() <= 0)
                throw Error(ErrorCode::InvalidArgument, "interval trigger requires seconds > 0");
            reject_unknown(trigger, {"type", "seconds"}, "interval trigger");
        } else if (trigger_type == "after_completion") {
            if (!trigger.contains("delay_seconds") || !trigger.at("delay_seconds").is_number_integer() || trigger.at("delay_seconds").get<std::int64_t>() < 0)
                throw Error(ErrorCode::InvalidArgument, "after_completion trigger requires delay_seconds >= 0");
            reject_unknown(trigger, {"type", "delay_seconds"}, "after_completion trigger");
        } else {
            throw Error(ErrorCode::InvalidArgument, "trigger type must be interval or after_completion");
        }
        if (scheduler.contains("retry_policy"))
            validate_retry_policy(scheduler.at("retry_policy"), "retry_policy");

        std::int64_t next_revision = 0;
        ProjectTableStore::transaction(*this,
            {"PROJECT", "PROJECT_CONFIGURATION", "PROJECT_SCHEDULE_STATE", "PROJECT_SCHEDULE_OCCURRENCE", "PROJECT_RUN_HISTORY"},
            [&](ProjectTableStore &tables) {
                const auto project_rows = tables.query("SELECT workflow FROM PROJECT LIMIT 1");
                if (project_rows.empty())
                    throw Error(ErrorCode::ProjectNotFound, "project workflow is missing");
                const auto workflow = Json::parse(project_rows.at(0).at("workflow").get<std::string>());

                const auto configuration_rows = tables.query(
                    "SELECT configuration_revision, settings FROM PROJECT_CONFIGURATION WHERE singleton = TRUE");
                if (configuration_rows.size() != 1)
                    throw Error(ErrorCode::SchemaMismatch, "project configuration row is missing");
                const auto current_revision = std::stoll(configuration_rows.at(0).at("configuration_revision").get<std::string>());
                if (current_revision != expected_revision)
                    throw Error(ErrorCode::InvalidArgument,
                                "project configuration revision is stale; read the latest configuration and retry");
                const auto stored_states = tables.query(
                    "SELECT schedule_id, generation, definition, lifecycle, active_occurrence_id "
                    "FROM PROJECT_SCHEDULE_STATE");
                const auto active_states = std::count_if(stored_states.begin(), stored_states.end(), [](const Json &state) {
                    return state.value("lifecycle", std::string{}) != "deleted";
                });
                if (active_states > 1)
                    throw Error(ErrorCode::SchemaMismatch,
                                "project contains multiple scheduler state records; one scheduler per project is supported");
                const auto existing = std::find_if(stored_states.begin(), stored_states.end(), [](const Json &state) {
                    return state.value("lifecycle", std::string{}) != "deleted";
                });
                const auto schedule_id = existing == stored_states.end()
                    ? std::string{"project-scheduler"}
                    : existing->value("schedule_id", std::string{"project-scheduler"});
                Json internal_schedule{
                    {"id", schedule_id},
                    {"workflow_id", workflow.value("metadata", Json::object()).value("workflow_id", std::string{})},
                    {"enabled", scheduler.at("enabled")},
                    {"execution_mode", scheduler.at("execution_mode")},
                    {"trigger", scheduler.at("trigger")}};
                if (scheduler.contains("retry_policy"))
                    internal_schedule["retry_policy"] = scheduler.at("retry_policy");
                Json definition = internal_schedule;
                definition.erase("enabled");
                const auto lifecycle = scheduler.value("enabled", false) ? "active" : "disabled";
                if (existing == stored_states.end()) {
                    tables.execute("INSERT INTO PROJECT_SCHEDULE_STATE (schedule_id, generation, definition, lifecycle) VALUES (" +
                        detail::sql_quote(schedule_id) + ", 1, " + detail::sql_quote(definition.dump()) + "::JSON, " +
                        detail::sql_quote(lifecycle) + ")");
                } else {
                    const auto generation = std::stoll(existing->at("generation").get<std::string>());
                    const auto stored_definition = Json::parse(existing->at("definition").get<std::string>());
                    const bool has_active_occurrence = !existing->at("active_occurrence_id").is_null() &&
                        !existing->at("active_occurrence_id").get<std::string>().empty();
                    const bool reactivating = existing->value("lifecycle", std::string{}) == "suspended" &&
                        scheduler.value("enabled", false);
                    const bool changed = stored_definition != definition || reactivating;
                    if (changed && has_active_occurrence) {
                        // Keep the admitted occurrence's definition and generation
                        // intact until it (including any retries) reaches a terminal
                        // outcome. The new project configuration is already saved;
                        // terminal handling applies it to the next recurrence.
                        tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET lifecycle = " + detail::sql_quote(lifecycle) +
                            ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(schedule_id));
                    } else if (changed) {
                        const auto next_generation = generation + 1;
                        tables.execute("UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = 'superseded', updated_at = CURRENT_TIMESTAMP "
                            "WHERE schedule_id = " + detail::sql_quote(schedule_id) + " AND generation = " +
                            std::to_string(generation) + " AND status IN ('pending', 'due')");
                        tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET generation = " + std::to_string(next_generation) +
                            ", definition = " + detail::sql_quote(definition.dump()) + "::JSON, lifecycle = " +
                            detail::sql_quote(lifecycle) + ", interval_anchor = NULL, next_due = NULL, retry_count = 0, "
                            "active_occurrence_id = NULL, last_diagnostic = NULL, updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " +
                            detail::sql_quote(schedule_id));
                    } else {
                        tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET lifecycle = " + detail::sql_quote(lifecycle) +
                            ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(schedule_id));
                    }
                }

                next_revision = current_revision + 1;
                tables.execute("UPDATE PROJECT_CONFIGURATION SET configuration_schema_version = " +
                    std::to_string(schema_version) + ", configuration_revision = " + std::to_string(next_revision) +
                    ", settings = " + detail::sql_quote(json_text(configuration)) + "::JSON WHERE singleton = TRUE");
            });
        configuration["configuration_revision"] = next_revision;
        return configuration;
    }

    Json Project::get_scheduler_state(std::size_t history_limit, std::size_t history_offset) const
    {
        if (history_limit > 1000) history_limit = 1000;
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        Json states = Json::array();
        Json occurrences = Json::array();
        Json history = Json::array();
        const auto load = [&](const std::string &sql, Json &destination) {
            duckdb_result result{};
            if (duckdb_query(connection.get(), sql.c_str(), &result) == DuckDBError) {
                const auto message = db_error(result);
                duckdb_destroy_result(&result);
                throw Error(ErrorCode::DatabaseError, message);
            }
            ResultGuard guard(result);
            for (idx_t row = 0; row < duckdb_row_count(&result); ++row) {
                Json object = Json::object();
                for (idx_t column = 0; column < duckdb_column_count(&result); ++column) {
                    const auto name = duckdb_column_name(&result, column);
                    object[name] = value_string(result, column, row);
                }
                destination.push_back(std::move(object));
            }
        };
        load("SELECT schedule_id, generation, definition, lifecycle, interval_anchor, next_due, retry_count, active_occurrence_id, last_diagnostic, updated_at FROM PROJECT_SCHEDULE_STATE WHERE lifecycle != 'deleted' ORDER BY updated_at DESC LIMIT 2", states);
        if (states.size() > 1)
            throw Error(ErrorCode::SchemaMismatch,
                        "project contains multiple scheduler state records; one scheduler per project is supported");
        load("SELECT schedule_id, generation, occurrence_key, due_at, status, attempt, active_launch_id, created_at, updated_at FROM PROJECT_SCHEDULE_OCCURRENCE ORDER BY due_at DESC LIMIT 1000", occurrences);
        load("SELECT launch_id, schedule_id, generation, occurrence_key, attempt, workflow_id, workflow_revision, trigger_kind, execution_mode, started_at, finished_at, outcome, redacted_error, created_at FROM PROJECT_RUN_HISTORY ORDER BY created_at DESC LIMIT " + std::to_string(history_limit) + " OFFSET " + std::to_string(history_offset), history);
        if (!states.empty()) states.front().erase("schedule_id");
        for (auto &occurrence : occurrences) occurrence.erase("schedule_id");
        for (auto &run : history) run.erase("schedule_id");
        return {{"scheduler", states.empty() ? Json(nullptr) : std::move(states.front())},
                {"occurrences", std::move(occurrences)},
                {"run_history", std::move(history)}, {"history_limit", history_limit},
                {"history_offset", history_offset}};
    }

    Json Project::collect_due_schedule_occurrences(const std::string &now_utc)
    {
        Json due = Json::array();
        const auto scheduler_now = now_utc.empty()
            ? std::string{"CURRENT_TIMESTAMP"}
            : std::string{"TRY_CAST("} + detail::sql_quote(now_utc) + " AS TIMESTAMP)";
        ProjectTableStore::transaction(*this,
            {"PROJECT_CONFIGURATION", "PROJECT_SCHEDULE_STATE", "PROJECT_SCHEDULE_OCCURRENCE"},
            [&](ProjectTableStore &tables) {
                if (!now_utc.empty()) {
                    const auto valid_time = tables.query("SELECT " + scheduler_now +
                        " IS NOT NULL AS valid FROM PROJECT_CONFIGURATION WHERE singleton = TRUE");
                    if (valid_time.empty() || valid_time.front().value("valid", std::string{}) != "true")
                        throw Error(ErrorCode::InvalidArgument, "scheduler clock value must be a valid UTC timestamp");
                }
                const auto settings = tables.query("SELECT settings FROM PROJECT_CONFIGURATION WHERE singleton = TRUE");
                if (settings.size() != 1) throw Error(ErrorCode::SchemaMismatch, "project configuration row is missing");
                const auto configuration = Json::parse(settings.front().at("settings").get<std::string>());
                if (!configuration.value("scheduler", Json::object()).value("enabled", false)) return;

                const auto states = tables.query(
                    "SELECT schedule_id, generation, definition, lifecycle, next_due, retry_count, active_occurrence_id "
                    "FROM PROJECT_SCHEDULE_STATE WHERE lifecycle = 'active' ORDER BY schedule_id");
                for (const auto &state : states) {
                    const auto id = state.at("schedule_id").get<std::string>();
                    const auto generation = std::stoll(state.at("generation").get<std::string>());
                    const auto definition = Json::parse(state.at("definition").get<std::string>());
                    const auto trigger = definition.value("trigger", Json::object());
                    const auto trigger_type = trigger.value("type", std::string{});
                    if (trigger_type != "interval" && trigger_type != "after_completion") continue;

                    auto next_due = state.at("next_due");
                    const bool has_active_occurrence = !state.at("active_occurrence_id").is_null() &&
                        !state.at("active_occurrence_id").get<std::string>().empty();
                    if (has_active_occurrence) {
                        // Keep an overdue interval due until the active run completes. The next
                        // scheduler tick will admit one coalesced occurrence, then advance next_due.
                        continue;
                    }
                    if (next_due.is_null()) {
                        if (trigger_type == "interval") {
                            const auto seconds = trigger.value("seconds", 0);
                            if (seconds <= 0) continue;
                            tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET interval_anchor = " + scheduler_now + ", "
                                "next_due = " + scheduler_now + " + " + std::to_string(seconds) + " * INTERVAL '1 second', "
                                "updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(id) +
                                " AND generation = " + std::to_string(generation) + " AND next_due IS NULL");
                            continue;
                        }
                        tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET next_due = " + scheduler_now + ", "
                            "updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(id) +
                            " AND generation = " + std::to_string(generation) + " AND next_due IS NULL");
                        next_due = tables.query("SELECT CAST(next_due AS VARCHAR) AS due_at FROM PROJECT_SCHEDULE_STATE WHERE schedule_id = " +
                            detail::sql_quote(id) + " AND generation = " + std::to_string(generation)).front().at("due_at");
                    }

                    const auto due_at = next_due.is_string() ? next_due.get<std::string>() : std::string{};
                    if (due_at.empty()) continue;
                    auto occurrences = tables.query("SELECT occurrence_key, status, attempt, CAST(due_at AS VARCHAR) AS due_at "
                        "FROM PROJECT_SCHEDULE_OCCURRENCE WHERE schedule_id = " + detail::sql_quote(id) +
                        " AND generation = " + std::to_string(generation) + " AND status IN ('pending', 'due') "
                        "AND due_at <= " + scheduler_now + " ORDER BY due_at LIMIT 1");
                    if (trigger_type == "after_completion" || occurrences.empty()) {
                        const auto due_check = tables.query("SELECT CAST(" + detail::sql_quote(due_at) +
                            " AS TIMESTAMP) <= " + scheduler_now + " AS due FROM PROJECT_SCHEDULE_STATE WHERE schedule_id = " +
                            detail::sql_quote(id));
                        if (due_check.empty() || due_check.front().value("due", std::string{}) != "true") continue;
                    }
                    if (occurrences.empty()) {
                        const auto key = (trigger_type == "interval" ? "interval:" : "after:") + due_at;
                        tables.execute("INSERT INTO PROJECT_SCHEDULE_OCCURRENCE (schedule_id, generation, occurrence_key, due_at, status) VALUES (" +
                            detail::sql_quote(id) + ", " + std::to_string(generation) + ", " + detail::sql_quote(key) + ", " +
                            "CAST(" + detail::sql_quote(due_at) + " AS TIMESTAMP), 'due') ON CONFLICT DO NOTHING");
                        occurrences = tables.query("SELECT occurrence_key, status, attempt, CAST(due_at AS VARCHAR) AS due_at "
                            "FROM PROJECT_SCHEDULE_OCCURRENCE WHERE schedule_id = " + detail::sql_quote(id) +
                            " AND generation = " + std::to_string(generation) + " AND occurrence_key = " + detail::sql_quote(key));
                    }

                    if (trigger_type == "interval") {
                        const auto seconds = trigger.value("seconds", 0);
                        if (seconds <= 0) continue;
                        tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET next_due = next_due + "
                            "(floor(date_diff('microsecond', next_due, " + scheduler_now + ") / (" + std::to_string(seconds) +
                            " * 1000000.0)) + 1) * " + std::to_string(seconds) +
                            " * INTERVAL '1 second', updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " +
                            detail::sql_quote(id) + " AND generation = " + std::to_string(generation));
                    } else {
                        tables.execute("UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = 'due', updated_at = CURRENT_TIMESTAMP "
                            "WHERE schedule_id = " + detail::sql_quote(id) + " AND generation = " +
                            std::to_string(generation) + " AND occurrence_key = " +
                            detail::sql_quote(occurrences.front().at("occurrence_key").get<std::string>()));
                    }

                    const auto key = occurrences.front().at("occurrence_key").get<std::string>();
                    const auto attempt = std::stoi(occurrences.front().at("attempt").get<std::string>()) + 1;
                    due.push_back(Json{{"schedule_id", id}, {"schedule_generation", generation},
                        {"occurrence_key", key}, {"attempt", attempt}, {"workflow_id", definition.value("workflow_id", std::string{})},
                        {"execution_mode", definition.value("execution_mode", std::string{"detailed"})},
                        {"trigger_kind", trigger_type}, {"trigger", trigger}});
                }
            });
        return due;
    }

    void Project::resolve_schedule_admission(const std::string &schedule_id, std::int64_t generation,
                                             const std::string &occurrence_key,
                                             const std::string &disposition,
                                             const std::string &diagnostic)
    {
        if (disposition != "skipped" && disposition != "suspended")
            throw Error(ErrorCode::InvalidArgument, "unsupported schedule admission disposition");
        ProjectTableStore::transaction(*this, {"PROJECT_SCHEDULE_STATE", "PROJECT_SCHEDULE_OCCURRENCE"},
            [&](ProjectTableStore &tables) {
                tables.execute("UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = " + detail::sql_quote(disposition) +
                    ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(schedule_id) +
                    " AND generation = " + std::to_string(generation) + " AND occurrence_key = " +
                    detail::sql_quote(occurrence_key) + " AND status IN ('pending', 'due')");
                if (disposition == "suspended")
                    tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET lifecycle = 'suspended', last_diagnostic = " +
                        (diagnostic.empty() ? std::string("NULL") : detail::sql_quote(diagnostic)) +
                        ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(schedule_id) +
                        " AND generation = " + std::to_string(generation) + " AND lifecycle = 'active'");
            });
    }

    Json Project::record_schedule_occurrence(const std::string &schedule_id, std::int64_t generation,
                                             const std::string &occurrence_key, const std::string &due_at)
    {
        if (schedule_id.empty() || generation < 1 || occurrence_key.empty() || due_at.empty())
            throw Error(ErrorCode::InvalidArgument, "schedule occurrence requires schedule_id, positive generation, occurrence_key, and due_at");
        Json occurrence;
        ProjectTableStore::transaction(*this, {"PROJECT_SCHEDULE_STATE", "PROJECT_SCHEDULE_OCCURRENCE"},
            [&](ProjectTableStore &tables) {
                const auto states = tables.query("SELECT generation, lifecycle FROM PROJECT_SCHEDULE_STATE WHERE schedule_id = " + detail::sql_quote(schedule_id));
                if (states.size() != 1 || std::stoll(states.at(0).at("generation").get<std::string>()) != generation ||
                    states.at(0).value("lifecycle", std::string{}) != "active")
                    throw Error(ErrorCode::InvalidArgument, "schedule is missing, disabled, or has a stale generation");
                tables.execute("INSERT INTO PROJECT_SCHEDULE_OCCURRENCE (schedule_id, generation, occurrence_key, due_at, status) VALUES (" +
                    detail::sql_quote(schedule_id) + ", " + std::to_string(generation) + ", " +
                    detail::sql_quote(occurrence_key) + ", TRY_CAST(" + detail::sql_quote(due_at) + " AS TIMESTAMP), 'pending') "
                    "ON CONFLICT (schedule_id, generation, occurrence_key) DO NOTHING");
                const auto rows = tables.query("SELECT schedule_id, generation, occurrence_key, due_at, status, attempt, active_launch_id "
                    "FROM PROJECT_SCHEDULE_OCCURRENCE WHERE schedule_id = " + detail::sql_quote(schedule_id) +
                    " AND generation = " + std::to_string(generation) + " AND occurrence_key = " + detail::sql_quote(occurrence_key));
                if (rows.size() != 1) throw Error(ErrorCode::DatabaseError, "schedule occurrence was not persisted");
                occurrence = rows.front();
            });
        return occurrence;
    }

    Project Project::copy(const ProjectOptions &options) const
    {
        const auto workflow_value = get_workflow();
        Project destination = Project::create(options);
        destination.set_workflow(workflow_value);
        return destination;
    }

    Workflow Project::get_workflow() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        return impl_->workflow;
    }

    void Project::set_workflow(Workflow workflow_value)
    {
        if (workflow_value.schema_version != 3)
            throw Error(ErrorCode::SchemaMismatch, "Unsupported workflow schema version");
        const auto execution = query_json("SELECT status FROM WORKFLOW_EXECUTION LIMIT 1");
        if (!execution.empty())
        {
            const auto status = execution.at(0).value("status", "");
            if (status == "queued" || status == "running" || status == "cancelling")
                throw Error(ErrorCode::InvalidArgument, "workflow mutation is blocked while an execution is active");
        }
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        prepared(connection.get(), "UPDATE PROJECT SET workflow = ?, updated_at = CURRENT_TIMESTAMP", "update workflow", [&](Statement statement)
                 { bind_text(statement, 1, json_text(workflow_value.to_json())); }, [](duckdb_result &) {});
        audit(connection.get(), "update", "workflow", workflow_value.to_json());
        impl_->workflow = workflow_value;
    }

    // Compare the expanded execution graph so edits to a reusable definition
    // invalidate its callers and their dependants while preserving unrelated results.
    static std::set<std::string> changed_workflow_producers(const Workflow &before, const Workflow &after,
                                                           const OperationRegistry &registry,
                                                           bool &loop_results_changed)
    {
        struct Graph
        {
            std::map<std::string, std::string> nodes;
            std::map<std::string, std::vector<std::string>> incoming;
            std::map<std::string, std::set<std::string>> outgoing;
            std::set<std::string> loop_nodes;
        };
        const auto build = [&](const Workflow &workflow) {
            Graph graph;
            const auto expanded = workflow.expand_subgraphs(&registry);
            const auto edge = [&](const std::string &source, const std::string &target,
                                  const std::string &ports) {
                graph.incoming[target].push_back(source + "\n" + ports);
                graph.outgoing[source].insert(target);
            };
            const auto node = [&](const WorkflowOperation &op) {
                graph.nodes[op.id] = Json{{"operation", op.operation}, {"parameters", op.parameters.to_json()},
                    {"inputs", op.inputs}, {"control", op.control}, {"scope_path", op.scope_path}}.dump();
            };
            const auto connection = [&](const WorkflowConnection &c) {
                edge(c.source_operation, c.target_operation, c.source_port + "\n" + c.target_port);
            };
            const auto control = [&](const Json &c) {
                edge(c.at("source_operation").get<std::string>(), c.at("target_operation").get<std::string>(),
                     c.value("source_port", std::string{}) + "\n" + c.value("target_port", std::string{}));
            };
            std::map<std::string, std::vector<std::string>> writers, readers;
            const auto variable = [&](const WorkflowOperation &op) {
                const auto *definition = registry.find(op.operation);
                if (!definition || definition->definition().operation_role != "variable") return;
                const auto name = op.parameters.values.value("name", std::string{});
                if (name.empty()) return;
                const auto action = definition->definition().variable_action;
                if (action == "create" || action == "set") writers[name].push_back(op.id);
                if (action == "get" || action == "set") readers[name].push_back(op.id);
            };
            for (const auto &op : expanded.operations) { node(op); variable(op); }
            for (const auto &c : expanded.connections) connection(c);
            for (const auto &c : expanded.control_connections) control(c);
            for (const auto &d : expanded.execution_dependencies)
                edge(d.source_operation, d.target_operation, "execution");
            for (const auto &branch : expanded.conditional_runtime)
                edge(branch.at("condition_operation").get<std::string>(), branch.at("operation_id").get<std::string>(),
                     "condition:" + branch.at("condition_port").get<std::string>());
            for (const auto &loop : expanded.for_each_runtime) {
                graph.loop_nodes.insert(loop.id);
                graph.nodes[loop.id] = Json{{"scope", loop.scope_path}, {"operation", loop.operation},
                    {"max_iterations", loop.max_iterations}, {"max_work_items", loop.max_work_items},
                    {"key_field", loop.key_field}, {"key_values", loop.key_values},
                    {"inputs", loop.inputs}, {"outputs", loop.outputs}}.dump();
                for (const auto &op : loop.operations) {
                    node(op);
                    variable(op);
                    graph.loop_nodes.insert(op.id);
                    // Loop outputs depend on the complete body and each iteration
                    // depends on the loop inputs.
                    edge(loop.id, op.id, "loop-input");
                    edge(op.id, loop.id, "loop-body");
                }
                for (const auto &c : loop.connections) connection(c);
                for (const auto &c : loop.control_connections) control(c);
                for (const auto &d : loop.execution_dependencies)
                    edge(d.source_operation, d.target_operation, "execution");
            }
            for (const auto &[name, sources] : writers)
                for (const auto &source : sources)
                    for (const auto &target : readers[name])
                        if (source != target) edge(source, target, "variable:" + name);
            return graph;
        };
        const auto old_graph = build(before);
        const auto new_graph = build(after);
        std::set<std::string> changed;
        for (const auto &[id, signature] : old_graph.nodes) {
            const auto current = new_graph.nodes.find(id);
            const auto incoming = [](const Graph &graph, const std::string &key) {
                const auto found = graph.incoming.find(key);
                return found == graph.incoming.end() ? std::vector<std::string>{} : found->second;
            };
            if (current == new_graph.nodes.end() || current->second != signature ||
                incoming(old_graph, id) != incoming(new_graph, id))
                changed.insert(id);
        }
        for (const auto &[id, _] : new_graph.nodes)
            if (!old_graph.nodes.contains(id)) changed.insert(id);
        std::vector<std::string> pending(changed.begin(), changed.end());
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const auto visit = [&](const Graph &graph) {
                const auto found = graph.outgoing.find(pending[i]);
                if (found != graph.outgoing.end())
                    for (const auto &target : found->second)
                        if (changed.insert(target).second) pending.push_back(target);
            };
            visit(old_graph);
            visit(new_graph);
        }
        for (const auto &id : changed)
            if (old_graph.loop_nodes.contains(id) || new_graph.loop_nodes.contains(id))
                loop_results_changed = true;
        return changed;
    }

    bool Project::workflow_result_is_current(const std::string &producer_instance, const std::string &scope_path,
                                            int revision, const OperationRegistry &registry) const
    {
        const auto current = get_workflow();
        if (revision < 1 || revision > current.version) return false;
        if (revision == current.version) return true;
        const auto rows = query_json("SELECT workflow FROM WORKFLOW_REVISION WHERE revision = " +
                                     std::to_string(revision));
        if (rows.size() != 1) return false;
        try {
            auto document = rows.at(0).at("workflow");
            if (document.is_string()) document = Json::parse(document.get<std::string>());
            const auto previous = Workflow::from_json(document);
            bool loop_changed = false;
            const auto changed = changed_workflow_producers(previous, current, registry, loop_changed);
            if (producer_instance.starts_with("loop-node-")) {
                if (loop_changed || scope_path.empty()) return false;
                auto template_path = std::regex_replace(scope_path, std::regex("/iteration:[0-9]+/key:[^/]+"), "");
                const auto expanded = current.expand_subgraphs(&registry);
                for (const auto &loop : expanded.for_each_runtime)
                    for (const auto &op : loop.operations)
                        if (op.scope_path == template_path) return !changed.contains(op.id);
                return false;
            }
            const auto expanded = current.expand_subgraphs(&registry);
            return std::any_of(expanded.operations.begin(), expanded.operations.end(),
                [&](const auto &op) { return op.id == producer_instance; }) &&
                !changed.contains(producer_instance);
        } catch (const Error &) { return false; }
          catch (const std::exception &) { return false; }
    }

    void Project::set_workflow(Workflow workflow_value, const OperationRegistry &registry,
                               bool require_connected_inputs)
    {
        const auto previous_workflow = get_workflow();
        workflow_value.validate(registry, require_connected_inputs);
        const auto execution = query_json("SELECT status FROM WORKFLOW_EXECUTION LIMIT 1");
        if (!execution.empty())
        {
            const auto status = execution.at(0).value("status", "");
            if (status == "queued" || status == "running" || status == "cancelling")
                throw Error(ErrorCode::InvalidArgument,
                            "workflow mutation is blocked while an execution is active");
        }
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        bool loop_results_changed = false;
        bool invalidate_all_results = false;
        std::set<std::string> changed_operations;
        try {
            changed_operations = changed_workflow_producers(previous_workflow, workflow_value, registry,
                                                            loop_results_changed);
        } catch (const Error &) {
            // An invalid previous definition cannot be compared safely.
            invalidate_all_results = true;
        }
        query(connection.get(), "BEGIN TRANSACTION", "begin workflow update");
        try {
            prepared(connection.get(), "UPDATE PROJECT SET workflow = ?, updated_at = CURRENT_TIMESTAMP", "update operation workflow", [&](Statement statement)
                     { bind_text(statement, 1, json_text(workflow_value.to_json())); }, [](duckdb_result &) {});
            prepared(connection.get(), "INSERT OR REPLACE INTO WORKFLOW_REVISION (revision, workflow) VALUES (?, ?)", "save operation workflow revision", [&](Statement statement)
                     { duckdb_bind_int32(statement, 1, workflow_value.version); bind_text(statement, 2, json_text(workflow_value.to_json())); }, [](duckdb_result &) {});
            if (invalidate_all_results) {
                query(connection.get(), "UPDATE RESULT_REGISTRY SET status = 'stale'",
                      "invalidate artifacts from invalid previous workflow");
            } else {
                for (const auto &operation_id : changed_operations)
                    query(connection.get(), "UPDATE RESULT_REGISTRY SET status = 'stale' WHERE status = 'published' AND producer_instance = " + detail::sql_quote(operation_id),
                          "invalidate changed operation artifacts");
                // Iteration instances have hashed identities.
                if (loop_results_changed)
                    query(connection.get(), "UPDATE RESULT_REGISTRY SET status = 'stale' WHERE status = 'published' AND producer_instance LIKE 'loop-node-%'",
                          "invalidate changed loop artifacts");
            }
            audit(connection.get(), "update", "workflow", workflow_value.to_json());
            query(connection.get(), "COMMIT", "commit workflow update");
        } catch (...) {
            try { query(connection.get(), "ROLLBACK", "rollback workflow update"); } catch (...) {}
            throw;
        }
        impl_->workflow = workflow_value;
    }

    void Project::clear_workflow_history()
    {
        const auto current = get_workflow();
        const auto inventory = get_result_inventory();
        const auto lineage_rows = query_json("SELECT result_id, source_result_id FROM RESULT_LINEAGE");

        std::unordered_set<std::string> current_instances;
        const auto execution_workflow = current.expand_subgraphs();
        for (const auto &operation : execution_workflow.operations)
            current_instances.insert(operation.id);

        const auto revision_of = [](const Json &artifact) {
            const auto value = artifact.find("workflow_revision");
            if (value == artifact.end() || value->is_null()) return -1;
            if (value->is_number_integer()) return value->get<int>();
            if (value->is_string() && !value->get<std::string>().empty()) return std::stoi(value->get<std::string>());
            return -1;
        };
        const auto text_of = [](const Json &object, const char *key) {
            const auto value = object.find(key);
            return value != object.end() && value->is_string() ? value->get<std::string>() : std::string{};
        };
        const auto key_of = [](const Json &artifact) {
            const auto text = [](const Json &object, const char *key) {
                const auto value = object.find(key);
                return value != object.end() && value->is_string() ? value->get<std::string>() : std::string{};
            };
            return text(artifact, "producer_instance") + "\n" + text(artifact, "contract_id");
        };
        std::unordered_map<std::string, std::string> retained_by_output;
        std::unordered_map<std::string, Json> retained;
        std::unordered_map<std::string, std::vector<std::string>> sources_by_artifact;
        for (const auto &lineage : lineage_rows)
            sources_by_artifact[text_of(lineage, "result_id")].push_back(text_of(lineage, "source_result_id"));
        for (const auto &artifact : inventory)
        {
            const auto producer = text_of(artifact, "producer_instance");
            if (text_of(artifact, "status") != "published" ||
                (!current_instances.contains(producer) && !producer.starts_with("loop-node-")))
                continue;
            const auto result_id = text_of(artifact, "result_id");
            const auto key = key_of(artifact);
            const auto previous = retained.find(key);
            if (previous == retained.end() ||
                revision_of(artifact) > revision_of(previous->second) ||
                (revision_of(artifact) == revision_of(previous->second) &&
                 text_of(artifact, "created_at") > text_of(previous->second, "created_at")))
            {
                retained[key] = artifact;
                retained_by_output[key] = result_id;
            }
        }
        // A current result can refer to an older published output, including a
        // variable value. Keep its full lineage even when a newer output exists.
        std::unordered_set<std::string> published_ids;
        for (const auto &artifact : inventory)
            if (text_of(artifact, "status") == "published")
                published_ids.insert(text_of(artifact, "result_id"));
        std::unordered_set<std::string> retained_ids;
        std::vector<std::string> pending;
        const auto retain = [&](const std::string &id) {
            if (published_ids.contains(id) && retained_ids.insert(id).second)
                pending.push_back(id);
        };
        for (const auto &[_, id] : retained_by_output) retain(id);
        for (const auto &binding : get_workflow_variable_outputs()) {
            if (!binding.contains("output_result_ids") || !binding.at("output_result_ids").is_object()) continue;
            for (const auto &[_, id] : binding.at("output_result_ids").items())
                if (id.is_string()) retain(id.get<std::string>());
        }
        for (std::size_t index = 0; index < pending.size(); ++index) {
            const auto sources = sources_by_artifact.find(pending[index]);
            if (sources != sources_by_artifact.end())
                for (const auto &source : sources->second) retain(source);
        }

        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);

        for (const auto &artifact : inventory)
        {
            const auto result_id = text_of(artifact, "result_id");
            if (retained_ids.contains(result_id)) continue;
            query(connection.get(), "DELETE FROM RESULT_LINEAGE WHERE result_id = " + detail::sql_quote(result_id) +
                                      " OR source_result_id = " + detail::sql_quote(result_id),
                  "clear removed workflow lineage");
            query(connection.get(), "DELETE FROM RESULT_REGISTRY WHERE result_id = " + detail::sql_quote(result_id),
                  "clear removed workflow artifact");
        }
        // Retained results still need their original workflow snapshots for
        // scoped input validation. Discard only revisions no retained result uses.
        query(connection.get(), "DELETE FROM WORKFLOW_REVISION WHERE revision <> " + std::to_string(current.version) +
              " AND NOT EXISTS (SELECT 1 FROM RESULT_REGISTRY AS result WHERE result.status = 'published' "
              "AND result.workflow_revision = WORKFLOW_REVISION.revision)", "clear unused workflow revisions");
        query(connection.get(), "DELETE FROM RESULT_CACHE_OUTPUT", "clear result cache outputs");
        query(connection.get(), "DELETE FROM RESULT_CACHE", "clear result cache entries");
        query(connection.get(), "DELETE FROM RESULT_LINEAGE AS lineage WHERE NOT EXISTS (SELECT 1 FROM RESULT_REGISTRY AS result WHERE result.result_id = lineage.result_id) OR NOT EXISTS (SELECT 1 FROM RESULT_REGISTRY AS source WHERE source.result_id = lineage.source_result_id)", "clear orphaned workflow lineage");
        audit(connection.get(), "update", "workflow", current.to_json());
    }

    void Project::clear_result_cache()
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        query(connection.get(), "DELETE FROM RESULT_CACHE_OUTPUT", "clear result cache outputs");
        query(connection.get(), "DELETE FROM RESULT_CACHE", "clear result cache entries");
    }

    std::size_t Project::invalidate_published_results(const std::string &reason)
    {
        if (reason.empty()) throw std::invalid_argument("result invalidation reason is required");
        std::size_t invalidated_count = 0;
        ProjectTableStore::transaction(*this,
            {"RESULT_REGISTRY", "RESULT_CACHE_OUTPUT", "RESULT_CACHE", "AUDIT_TRAIL"},
            [&](ProjectTableStore &tables) {
                const auto count = tables.scalar(
                    "SELECT COUNT(*) FROM RESULT_REGISTRY WHERE status = 'published'");
                if (!count) throw Error(ErrorCode::DatabaseError, "count published results returned no value");
                invalidated_count = static_cast<std::size_t>(std::stoull(*count));
                tables.execute("UPDATE RESULT_REGISTRY SET status = 'stale' WHERE status = 'published'");
                tables.execute("DELETE FROM RESULT_CACHE_OUTPUT");
                tables.execute("DELETE FROM RESULT_CACHE");
                const auto details = Json{{"reason", reason}, {"invalidated_results", invalidated_count}}.dump();
                tables.execute("INSERT INTO AUDIT_TRAIL (operation_type, object_type, operation_details) VALUES "
                               "('invalidate', 'results', CAST(" + sql_quote(details) + " AS JSON))");
            });
        return invalidated_count;
    }

    void Project::clear_all_results()
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        query(connection.get(), "DELETE FROM RESULT_LINEAGE", "clear result lineage");
        query(connection.get(), "DELETE FROM RESULT_REGISTRY", "clear result registry");
        query(connection.get(), "DELETE FROM RESULT_CACHE_OUTPUT", "clear result cache outputs");
        query(connection.get(), "DELETE FROM RESULT_CACHE", "clear result cache entries");
        query(connection.get(),
              "UPDATE WORKFLOW_EXECUTION SET status = 'idle', progress = '{}', result_reference = NULL, "
              "error = NULL, process_id = NULL, server_id = NULL, started_at = NULL, completed_at = NULL, "
              "updated_at = CURRENT_TIMESTAMP",
              "reset workflow status after clearing results");
    }

    void Project::clear_results_for_producer_instance(const std::string &producer_instance)
    {
        if (producer_instance.empty()) throw std::invalid_argument("producer instance is required");
        const auto inventory = get_result_inventory();
        std::vector<std::string> result_ids;
        for (const auto &artifact : inventory) {
            const auto text = [&artifact](const char *key) {
                const auto value = artifact.find(key);
                return value != artifact.end() && value->is_string()
                    ? value->get<std::string>() : std::string{};
            };
            if (text("producer_instance") != producer_instance) continue;
            const auto result_id = text("result_id");
            if (!result_id.empty()) result_ids.push_back(result_id);
        }
        if (result_ids.empty()) return;

        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        std::string ids;
        for (const auto &result_id : result_ids) {
            if (!ids.empty()) ids += ",";
            ids += detail::sql_quote(result_id);
        }
        query(connection.get(), "DELETE FROM RESULT_LINEAGE WHERE result_id IN (" + ids + ") OR source_result_id IN (" + ids + ")", "clear operation result lineage");
        query(connection.get(), "DELETE FROM RESULT_REGISTRY WHERE result_id IN (" + ids + ")", "clear operation results");
        query(connection.get(), "DELETE FROM RESULT_CACHE_OUTPUT WHERE result_id IN (" + ids + ")", "clear operation result cache outputs");
        query(connection.get(), "DELETE FROM RESULT_CACHE", "invalidate result cache entries");
    }

    std::vector<std::string> Project::list_tables() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        std::vector<std::string> output;
        query(connection.get(), "SELECT table_name FROM information_schema.tables WHERE table_schema = 'main' ORDER BY table_name", "list tables");
        duckdb_result result{};
        if (duckdb_query(connection.get(), "SELECT table_name FROM information_schema.tables WHERE table_schema = 'main' ORDER BY table_name", &result) == DuckDBError)
        {
            const std::string message = db_error(result);
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, message);
        }
        ResultGuard guard(result);
        for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
            output.push_back(value_string(result, 0, row));
        return output;
    }

    void Project::execute_sql(const std::string &sql) const
    {
        timing::Scope timing_scope("project_execute_sql");
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        query(connection.get(), sql, "execute project SQL");
    }

    void Project::table_transaction(
        const std::vector<std::string> &owned_tables,
        const std::function<void(ProjectTableStore &)> &callback)
    {
        if (!callback)
            throw Error(ErrorCode::InvalidArgument, "table transaction callback is required");
        std::unique_lock lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        query(connection.get(), "BEGIN TRANSACTION", "begin project table transaction");
        ProjectTableStore store(*this, owned_tables, static_cast<void *>(connection.get()));
        // Serialize every project database connection for the full transaction.
        // DuckDB rejects a concurrent open of the same file while this transaction
        // owns its connection. Transaction callbacks must use `store` rather than
        // reentering Project methods.
        try
        {
            callback(store);
            ensure_active(*impl_);
            query(connection.get(), "COMMIT", "commit project table transaction");
        }
        catch (...)
        {
            try
            {
                query(connection.get(), "ROLLBACK", "rollback project table transaction");
            }
            catch (...)
            {
            }
            throw;
        }
    }

    void Project::append_rows(const std::string &table_name,
                              const std::vector<std::string> &column_names,
                              const std::vector<std::vector<std::optional<std::string>>> &rows) const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);

        duckdb_appender appender = nullptr;
        if (duckdb_appender_create(connection.get(), nullptr, table_name.c_str(), &appender) == DuckDBError)
        {
            const char *message = appender ? duckdb_appender_error(appender) : nullptr;
            throw Error(ErrorCode::DatabaseError,
                        message ? message : ("create DuckDB appender failed for " + table_name));
        }
        AppenderGuard appender_guard(&appender);

        // Select only the supplied columns as the appender's active column list; every
        // other table column (e.g. created_at) is filled with its DEFAULT value.
        for (const auto &name : column_names)
        {
            if (duckdb_appender_add_column(appender, name.c_str()) == DuckDBError)
            {
                const char *message = duckdb_appender_error(appender);
                throw Error(ErrorCode::DatabaseError,
                            message ? message : ("add appender column " + name));
            }
        }

        // Reflect each active column's DuckDB type so numeric values are appended as
        // numbers (not text), matching the R bindings' typed append behaviour.
        const idx_t active_columns = duckdb_appender_column_count(appender);
        std::vector<duckdb_type> types(static_cast<std::size_t>(active_columns));
        for (idx_t col = 0; col < active_columns; ++col)
        {
            duckdb_logical_type logical = duckdb_appender_column_type(appender, col);
            types[static_cast<std::size_t>(col)] = duckdb_get_type_id(logical);
            duckdb_destroy_logical_type(&logical);
        }

        for (const auto &row : rows)
        {
            if (row.size() != column_names.size())
            {
                throw Error(ErrorCode::InvalidArgument,
                            "append_rows row/column count mismatch for " + table_name);
            }
            if (duckdb_appender_begin_row(appender) == DuckDBError)
            {
                const char *message = duckdb_appender_error(appender);
                throw Error(ErrorCode::DatabaseError, message ? message : "begin appender row");
            }
            for (idx_t col = 0; col < active_columns; ++col)
            {
                const auto &cell = row[static_cast<std::size_t>(col)];
                duckdb_state state = DuckDBSuccess;
                if (!cell)
                {
                    state = duckdb_append_null(appender);
                }
                else
                {
                    switch (types[static_cast<std::size_t>(col)])
                    {
                    case DUCKDB_TYPE_VARCHAR:
                        state = duckdb_append_varchar(appender, cell->c_str());
                        break;
                    case DUCKDB_TYPE_DOUBLE:
                        state = duckdb_append_double(appender, std::stod(*cell));
                        break;
                    case DUCKDB_TYPE_FLOAT:
                        state = duckdb_append_float(appender, std::stof(*cell));
                        break;
                    case DUCKDB_TYPE_INTEGER:
                        state = duckdb_append_int32(appender, static_cast<std::int32_t>(std::stoll(*cell)));
                        break;
                    case DUCKDB_TYPE_BIGINT:
                        state = duckdb_append_int64(appender, std::stoll(*cell));
                        break;
                    case DUCKDB_TYPE_SMALLINT:
                        state = duckdb_append_int16(appender, static_cast<std::int16_t>(std::stoll(*cell)));
                        break;
                    case DUCKDB_TYPE_TINYINT:
                        state = duckdb_append_int8(appender, static_cast<std::int8_t>(std::stoll(*cell)));
                        break;
                    case DUCKDB_TYPE_BOOLEAN:
                        state = duckdb_append_bool(appender, *cell == "true" || *cell == "TRUE" || *cell == "1");
                        break;
                    default:
                        throw Error(ErrorCode::DatabaseError,
                                    "append_rows unsupported column type for " + table_name + " col " + std::to_string(col));
                    }
                }
                if (state == DuckDBError)
                {
                    const char *message = duckdb_appender_error(appender);
                    throw Error(ErrorCode::DatabaseError, message ? message : "append appender value");
                }
            }
            if (duckdb_appender_end_row(appender) == DuckDBError)
            {
                const char *message = duckdb_appender_error(appender);
                throw Error(ErrorCode::DatabaseError, message ? message : "end appender row");
            }
        }
        if (duckdb_appender_close(appender) == DuckDBError)
        {
            const char *message = duckdb_appender_error(appender);
            throw Error(ErrorCode::DatabaseError, message ? message : "close appender");
        }
    }

    Json Project::query_json(const std::string &sql, std::uint64_t timeout_ms) const
    {
        timing::Scope timing_scope("project_query_json");
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        detail::QueryDeadlineWatchdog deadline(connection.get(), timeout_ms);
        Json rows = Json::array();
        duckdb_result result;
        if (duckdb_query(connection.get(), sql.c_str(), &result) == DuckDBError)
        {
            const std::string message = deadline.expired()
                ? "query exceeded its configured time limit"
                : duckdb_result_error(&result) ? duckdb_result_error(&result) : "query failed";
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, message);
        }
        detail::ResultGuard result_guard(result);
        const auto columns = duckdb_column_count(&result);
        const auto count = duckdb_row_count(&result);
        for (idx_t row = 0; row < count; ++row)
        {
            if (deadline.expired())
                throw Error(ErrorCode::DatabaseError, "query exceeded its configured time limit");
            Json object = Json::object();
            for (idx_t column = 0; column < columns; ++column)
            {
                const auto name = duckdb_column_name(&result, column);
                if (duckdb_value_is_null(&result, column, row))
                    object[name] = nullptr;
                else
                {
                    char *value = duckdb_value_varchar(&result, column, row);
                    object[name] = value ? value : "";
                    if (value)
                        duckdb_free(value);
                }
            }
            rows.push_back(std::move(object));
        }
        if (deadline.expired())
            throw Error(ErrorCode::DatabaseError, "query exceeded its configured time limit");
        deadline.stop();
        return rows;
    }

    std::vector<AuditEntry> Project::get_audit_trail() const
    {
        std::lock_guard lock(impl_->mutex);
        ensure_active(*impl_);
        Connection connection(*impl_);
        std::vector<AuditEntry> output;
        prepared(connection.get(), "SELECT operation_type, object_type, operation_details, created_at FROM AUDIT_TRAIL ORDER BY created_at ASC", "read audit trail", [&](Statement statement) {}, [&](duckdb_result &result)
                 { for (idx_t row = 0; row < duckdb_row_count(&result); ++row) output.push_back({value_string(result, 0, row), value_string(result, 1, row), parse_json(value_string(result, 2, row), "audit details"), value_string(result, 3, row)}); });
        return output;
    }

    Json Project::get_workflow_execution() const
    {
        return query_json("SELECT workflow_revision, step_index, operation, parameters, parameter_hash, status, completed_at, result_reference, error_message AS error, cache_key FROM WORKFLOW_EXECUTION_STEP ORDER BY workflow_revision, step_index");
    }

    Json Project::get_workflow_variable_outputs() const
    {
        const auto rows = query_json("SELECT result_reference FROM WORKFLOW_EXECUTION LIMIT 1");
        if (rows.empty() || !rows.front().at("result_reference").is_string()) return Json::array();
        const auto text = rows.front().at("result_reference").get<std::string>();
        if (text.empty()) return Json::array();
        const auto value = Json::parse(text, nullptr, false);
        return value.is_array() ? value : Json::array();
    }

    std::string Project::read_workflow_variable(const OperationDefinition &definition, const std::string &name,
                                                const OperationRegistry &registry) const
    {
        if (name.empty() || definition.output_ports.size() != 1)
            throw Error(ErrorCode::WorkflowValidation, "Variable name and one output are required");
        const auto &port = definition.output_ports.front();
        const auto type = port.schema.dump();
        const auto bindings = get_workflow_variable_outputs();
        const auto workflow = get_workflow();
        const auto inventory = get_result_inventory();
        for (auto it = bindings.rbegin(); it != bindings.rend(); ++it) {
            std::string binding_name = it->value("name", std::string{});
            std::string binding_type = it->value("type", std::string{});
            std::string action = it->value("action", std::string{});
            if (binding_name.empty() && it->value("scope_path", std::string{}).empty()) {
                const auto node_id = it->value("node_id", std::string{});
                const auto node = std::find_if(workflow.operations.begin(), workflow.operations.end(),
                    [&](const auto &candidate) { return candidate.id == node_id; });
                if (node != workflow.operations.end()) {
                    const auto *operation = registry.find(node->operation);
                    if (operation && operation->definition().operation_role == "variable" &&
                        operation->definition().output_ports.size() == 1) {
                        binding_name = node->parameters.values.value("name", std::string{});
                        binding_type = operation->definition().output_ports.front().schema.dump();
                        action = operation->definition().variable_action;
                    }
                }
            }
            if (binding_name != name || action == "get") continue;
            if (binding_type != type)
                throw Error(ErrorCode::WorkflowValidation, "Variable type mismatch: " + name);
            const auto &ids = it->at("output_result_ids");
            const auto result_id = ids.value(port.id, std::string{});
            const auto published = std::find_if(inventory.begin(), inventory.end(), [&](const auto &result) {
                return result.value("result_id", std::string{}) == result_id &&
                       result.value("status", std::string{}) == "published";
            });
            if (published != inventory.end()) return result_id;
        }
        throw Error(ErrorCode::WorkflowValidation,
                    "Variable has no published value: " + name + ". Run its Create variable node first.");
    }

    Json Project::record_standalone_variable_output(const OperationDefinition &definition, const Json &parameters,
                                                    const std::string &node_id, const Json &emitted_results,
                                                    const std::string &scope_path)
    {
        if (definition.output_ports.size() != 1 || !emitted_results.is_object())
            throw Error(ErrorCode::WorkflowValidation, "Variable operation requires one output");
        const auto &port = definition.output_ports.front();
        const auto result_id = emitted_results.at(port.id).value("result_id", std::string{});
        if (result_id.empty())
            throw Error(ErrorCode::WorkflowValidation, "Variable output must reference a published result");
        const auto name = parameters.at("name").get<std::string>();
        if (name.empty()) throw Error(ErrorCode::WorkflowValidation, "Variable name must not be empty");
        std::lock_guard execution_lock(impl_->workflow_execution_mutex);
        auto bindings = get_workflow_variable_outputs();
        // A standalone node has one current binding, even when it is run repeatedly.
        for (auto it = bindings.begin(); it != bindings.end();) {
            if (it->value("node_id", std::string{}) == node_id &&
                it->value("scope_path", std::string{}) == scope_path) it = bindings.erase(it);
            else ++it;
        }
        Json binding{{"node_id", node_id}, {"scope_path", scope_path}, {"name", name}, {"action", definition.variable_action},
                     {"type", port.schema.dump()}, {"output_result_ids", {{port.id, result_id}}}};
        bindings.push_back(binding);
        const auto workflow = get_workflow();
        {
            std::lock_guard lock(impl_->mutex);
            ensure_active(*impl_);
            Connection connection(*impl_);
            query(connection.get(), "INSERT INTO WORKFLOW_EXECUTION (workflow_revision, launch_snapshot, status) SELECT " +
                  std::to_string(workflow.version) + ", " + sql_quote(workflow.to_json().dump()) +
                  ", 'idle' WHERE NOT EXISTS (SELECT 1 FROM WORKFLOW_EXECUTION)", "initialize variable bindings");
            query(connection.get(), "UPDATE WORKFLOW_EXECUTION SET result_reference = " + sql_quote(bindings.dump()) +
                  ", updated_at = CURRENT_TIMESTAMP", "save standalone variable output");
        }
        return binding;
    }

    Json Project::get_workflow_execution_summary() const
    {
        const auto rows = query_json(
            "SELECT "
            "COALESCE((SELECT status FROM WORKFLOW_EXECUTION LIMIT 1), 'idle') AS execution_status, "
            "COALESCE((SELECT json_extract_string(progress, '$.launch_id') FROM WORKFLOW_EXECUTION LIMIT 1), '') AS launch_id, "
            "COALESCE(SUM(CASE WHEN status = 'completed' THEN 1 ELSE 0 END), 0) AS completed_steps, "
            "COALESCE(MAX(CASE WHEN status IN ('running', 'failed') THEN step_index ELSE 0 END), 0) AS current_step "
            "FROM WORKFLOW_EXECUTION_STEP");
        if (rows.empty()) return Json{{"execution_status", "idle"}, {"completed_steps", 0}, {"current_step", 0}};
        return rows.front();
    }

    Json Project::get_result_inventory() const
    {
        timing::Scope timing_scope("result_inventory");
        return query_json("SELECT result_id, contract_id, representation, payload, producer_operation, producer_instance, workflow_revision, status, created_at FROM RESULT_REGISTRY ORDER BY created_at, result_id");
    }

    Json Project::get_current_result_inventory() const
    {
        // This core API can read the DuckDB registration only. Table payloads
        return query_json("SELECT result_id, contract_id, representation, payload, producer_operation, producer_instance, workflow_revision, status, created_at FROM (SELECT *, ROW_NUMBER() OVER (PARTITION BY producer_instance, contract_id ORDER BY workflow_revision DESC, created_at DESC, result_id DESC) AS artifact_rank FROM RESULT_REGISTRY WHERE status = 'published') AS current_artifacts WHERE artifact_rank = 1 ORDER BY producer_instance, contract_id");
    }

    void Project::register_result_manifest(const Json &manifest)
    {
        register_result_manifests({manifest});
    }

    void Project::register_result_manifests(const std::vector<Json> &manifests)
    {
        timing::Scope timing_scope("register_manifests");
        struct Registration {
            std::string result_id;
            std::string contract_id;
            std::string representation;
            std::string producer_operation;
            std::string producer_instance;
            int revision;
            std::vector<std::tuple<std::string, std::string, std::string>> inputs;
        };
        if (manifests.empty()) return;
        std::vector<Registration> registrations;
        registrations.reserve(manifests.size());
        std::set<std::string> result_ids;
        for (const auto &manifest : manifests) {
            Registration registration;
            registration.result_id = manifest.value("result_id", std::string{});
            registration.contract_id = manifest.value("contract_id", std::string{});
            registration.producer_operation = manifest.value("producer_operation", std::string{});
            registration.producer_instance = manifest.value("producer_instance", std::string{});
            registration.representation = manifest.value("kind", std::string{"binary"});
            registration.revision = manifest.value("workflow_revision", 0);
            if (registration.result_id.empty() || registration.contract_id.empty() ||
                registration.producer_operation.empty() || registration.producer_instance.empty() ||
                manifest.value("state", std::string{}) != "published")
                throw Error(ErrorCode::InvalidArgument, "invalid published result manifest registration");
            if (!result_ids.insert(registration.result_id).second)
                throw Error(ErrorCode::InvalidArgument,
                            "published result manifest batch contains duplicate result_id: " + registration.result_id);
            const auto provenance = manifest.value("provenance", Json::object());
            const auto lineage = provenance.value("lineage_inputs", Json::array());
            if (!lineage.is_array())
                throw Error(ErrorCode::InvalidArgument, "published result lineage_inputs must be an array");
            registration.inputs.reserve(lineage.size());
            for (const auto &source : lineage) {
                if (!source.is_object())
                    throw Error(ErrorCode::InvalidArgument, "published result lineage entry must be an object");
                const auto source_result_id = source.value("result_id", std::string{});
                const auto source_port = source.value("source_port", std::string{});
                const auto target_port = source.value("target_port", std::string{});
                if (source_result_id.empty() || source_port.empty() || target_port.empty())
                    throw Error(ErrorCode::InvalidArgument, "published result lineage entry is incomplete");
                registration.inputs.emplace_back(source_result_id, source_port, target_port);
            }
            registrations.push_back(std::move(registration));
        }
        ProjectTableStore::transaction(*this, {}, [&](ProjectTableStore &tables) {
            for (const auto &registration : registrations) {
                tables.execute("INSERT OR REPLACE INTO RESULT_REGISTRY "
                    "(result_id, contract_id, representation, payload, producer_operation, "
                    "producer_instance, workflow_revision, status) VALUES (" +
                    detail::sql_quote(registration.result_id) + ", " +
                    detail::sql_quote(registration.contract_id) + ", " +
                    detail::sql_quote(registration.representation) + ", NULL, " +
                    detail::sql_quote(registration.producer_operation) + ", " +
                    detail::sql_quote(registration.producer_instance) + ", " +
                    std::to_string(registration.revision) + ", 'published')");
                tables.execute("DELETE FROM RESULT_LINEAGE WHERE result_id = " +
                               detail::sql_quote(registration.result_id));
                tables.append_artifact_lineage(registration.result_id, registration.inputs);
            }
        });
    }

    Json Project::resolve_workflow_inputs(const std::string &operation_id) const
    {
        return resolve_workflow_inputs(operation_id, Json::object());
    }

    Json Project::resolve_workflow_inputs(const std::string &operation_id,
                                          const Json &current_artifacts) const
    {
        return resolve_workflow_inputs(get_workflow(), operation_id, current_artifacts);
    }

    Json Project::resolve_workflow_inputs(const Workflow &workflow,
                                          const std::string &operation_id,
                                          const Json &current_artifacts,
                                          const OperationRegistry *registry) const
    {
        timing::Scope timing_scope("resolve_inputs");
        if (operation_id.empty())
            throw Error(ErrorCode::InvalidArgument, "operation_id is required");
        const auto inventory = get_result_inventory();
        Json resolved = Json::object();
        const auto accepts_many = [&](const std::string &target_port) {
            if (!registry) return false;
            const auto instance = std::find_if(workflow.operations.begin(), workflow.operations.end(),
                [&](const WorkflowOperation &candidate) { return candidate.id == operation_id; });
            if (instance == workflow.operations.end()) return false;
            const auto *operation = registry->find(instance->operation);
            if (!operation) return false;
            const auto &ports = operation->definition().input_ports;
            const auto port = std::find_if(ports.begin(), ports.end(), [&](const auto &candidate) {
                return candidate.id == target_port;
            });
            return port != ports.end() && port->cardinality == "many";
        };
        const auto assign_input = [&](const std::string &target_port, Json value) {
            if (accepts_many(target_port)) {
                if (!resolved.contains(target_port)) resolved[target_port] = Json::array();
                resolved[target_port].push_back(std::move(value));
            } else {
                resolved[target_port] = std::move(value);
            }
        };
        for (const auto &connection : workflow.connections) {
            if (connection.target_operation != operation_id) continue;
            const Json *selected = nullptr;
            const auto current_source = current_artifacts.value(connection.source_operation, Json::object());
            const auto current_reference = current_source.value(connection.source_port, Json{});
            if (connection.source_port.rfind("input:", 0) == 0 && current_source.contains(connection.source_port)) {
                assign_input(connection.target_port, current_reference);
                continue;
            }
            const auto current_result_id = current_reference.is_string()
                ? current_reference.get<std::string>()
                : current_reference.is_object() ? current_reference.value("result_id", std::string{}) : std::string{};
            Json external_reference;
            const bool has_external_reference = current_reference.is_object() &&
                !current_reference.value("result_id", std::string{}).empty();
            if (has_external_reference)
                external_reference = current_reference;
            if (!current_result_id.empty()) {
                for (const auto &artifact : inventory)
                    if (artifact.value("result_id", "") == current_result_id &&
                        artifact.value("status", "") == "published") {
                        selected = &artifact;
                        break;
                    }
            }
            if (selected == nullptr && has_external_reference)
                selected = &external_reference;
            int selected_revision = -1;
            std::string selected_created_at;
            std::string selected_result_id;
            if (!has_external_reference) {
            for (const auto &artifact : inventory) {
                if (!current_result_id.empty() && selected != nullptr)
                    break;
                const auto contract = artifact.value("contract_id", "");
                const bool port_matches = contract == connection.source_port ||
                    contract == "table" ||
                    (contract.size() > connection.source_port.size() + 1 &&
                     contract.ends_with("#" + connection.source_port));
                if (artifact.value("producer_instance", "") == connection.source_operation &&
                    port_matches &&
                    artifact.value("status", "") == "published") {
                    int revision = -1;
                    try {
                        const auto revision_value = artifact.find("workflow_revision");
                        if (revision_value == artifact.end() || revision_value->is_null()) continue;
                        if (revision_value->is_number_integer()) revision = revision_value->get<int>();
                        else if (revision_value->is_string()) revision = std::stoi(revision_value->get<std::string>());
                        else continue;
                    } catch (...) { continue; }
                    if (revision > workflow.version)
                        continue;
                    const auto created_at = artifact.value("created_at", "");
                    const auto result_id = artifact.value("result_id", "");
                    const bool older_revision = revision < selected_revision;
                    const bool same_revision_older = revision == selected_revision &&
                        selected != nullptr &&
                        (created_at < selected_created_at ||
                         (created_at == selected_created_at && result_id <= selected_result_id));
                    if (older_revision || same_revision_older)
                        continue;
                    selected = &artifact;
                    selected_revision = revision;
                    selected_created_at = created_at;
                    selected_result_id = result_id;
                }
            }
            }
            if (selected == nullptr)
                throw Error(ErrorCode::WorkflowValidation,
                            "No published artifact for connection " +
                            connection.source_operation + "." + connection.source_port);
            if (connection.target_port.rfind("parameter:", 0) == 0) {
                const auto representation = selected->value(
                    "representation", selected->value("kind", std::string{}));
                if (representation == "table") {
                    const auto result_id = selected->value("result_id", std::string{});
                    if (result_id.empty())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "Table result has no result_id for connection " +
                                    connection.source_operation + "." + connection.source_port);
                    assign_input(connection.target_port, Json{
                        {"$result_ref", result_id}, {"result_id", result_id},
                        {"output_port_id", connection.source_port},
                        {"contract_id", selected->value("contract_id", std::string{})},
                        {"producer_operation", selected->value("producer_operation", std::string{})},
                        {"producer_instance", selected->value("producer_instance", connection.source_operation)}});
                } else if (representation == "json") {
                    const auto payload = selected->find("payload");
                    if (payload != selected->end())
                        assign_input(connection.target_port, *payload);
                    else
                        throw Error(ErrorCode::WorkflowValidation,
                                    "JSON result payload is unavailable for connection " +
                                    connection.source_operation + "." + connection.source_port);
                } else
                    assign_input(connection.target_port, nullptr);
            } else {
                assign_input(connection.target_port, *selected);
            }
        }
        return resolved;
    }

    Json Project::run_operation_graph(const OperationRegistry &registry,
                                      OperationRunner runner,
                                      const std::atomic_bool *cancellation)
    {
        if (!runner)
            throw Error(ErrorCode::MethodExecution,
                        "Workflow execution requires the service operation runner");
        std::lock_guard execution_lock(impl_->workflow_execution_mutex);
        const auto cancelled = [&] {
            return cancellation ? cancellation->load(std::memory_order_relaxed) : cancellation_requested();
        };
        const auto workflow = get_workflow();
        workflow.validate(registry);
        const auto execution_workflow = workflow.expand_subgraphs(&registry);
        const std::string launch_snapshot = workflow.to_json().dump();
        {
            std::lock_guard lock(impl_->mutex);
            ensure_active(*impl_);
            Connection connection(*impl_);
            initialize_execution_row(connection.get(), workflow.version, launch_snapshot);
            query(connection.get(), "DELETE FROM WORKFLOW_EXECUTION_STEP", "reset graph execution steps");
            query(connection.get(), "UPDATE WORKFLOW_EXECUTION SET result_reference = NULL", "reset variable output bindings");
        }
        std::map<std::string, const WorkflowOperation *> by_id;
        std::map<std::string, std::size_t> indegree;
        std::map<std::string, std::vector<std::string>> outgoing;
        for (const auto &operation : execution_workflow.operations) {
            by_id.emplace(operation.id, &operation);
            indegree[operation.id] = 0;
        }
        for (const auto &connection : execution_workflow.connections) {
            outgoing[connection.source_operation].push_back(connection.target_operation);
            ++indegree[connection.target_operation];
        }
        for (const auto &dependency : execution_workflow.execution_dependencies) {
            outgoing[dependency.source_operation].push_back(dependency.target_operation);
            ++indegree[dependency.target_operation];
        }
        std::vector<std::string> ready;
        for (const auto &[id, degree] : indegree) if (degree == 0) ready.push_back(id);
        Json executions = Json::array();
        Json current_artifacts = Json::object();
        // Values are immutable result references (or small inline boundary values).
        // The map belongs to this run and is shared by all iteration scopes.
        std::map<std::string, std::pair<std::string, Json>> workflow_variables;
        Json variable_outputs = Json::array();
        const auto run_variable = [&](const OperationDefinition &definition, const Json &parameters,
                                      const Json &inputs, const std::string &instance) -> Json {
            const auto name = parameters.at("name").get<std::string>();
            if (name.empty()) throw Error(ErrorCode::WorkflowValidation, "Variable name must not be empty");
            if (definition.output_ports.size() != 1)
                throw Error(ErrorCode::WorkflowValidation, "Variable operation requires one output");
            const auto &port = definition.output_ports.front();
            const auto type = port.schema.value("type", std::string{}) + ":" + port.schema.dump();
            const auto found = workflow_variables.find(name);
            if (found != workflow_variables.end() && found->second.first != type)
                throw Error(ErrorCode::WorkflowValidation, "Variable type mismatch: " + name);
            if (definition.variable_action == "create") {
                auto result = runner(definition.id, parameters, instance, Json::object(), "", false);
                if (!result.contains("emitted_results") || !result.at("emitted_results").contains(port.id))
                    throw Error(ErrorCode::WorkflowValidation, "Variable initialization did not publish: " + name);
                workflow_variables[name] = {type, result.at("emitted_results").at(port.id)};
                return result;
            }
            if (found == workflow_variables.end())
                throw Error(ErrorCode::WorkflowValidation, "Variable has not been created: " + name);
            if (definition.variable_action == "set") {
                if (!inputs.contains(port.id))
                    throw Error(ErrorCode::WorkflowValidation, "Variable set requires a value: " + name);
                workflow_variables[name] = {type, inputs.at(port.id)};
            }
            return Json{{"status", "completed"}, {"emitted_results", {{port.id, workflow_variables.at(name).second}}}};
        };
        const auto is_variable = [](const OperationDefinition &definition) {
            return definition.operation_role == "variable";
        };
        const auto output_result_ids = [](const Json &result) {
            Json ids = Json::object();
            if (!result.contains("emitted_results") || !result.at("emitted_results").is_object()) return ids;
            for (const auto &[port, reference] : result.at("emitted_results").items())
                if (reference.is_object() && reference.contains("result_id") && reference.at("result_id").is_string())
                    ids[port] = reference.at("result_id");
            return ids;
        };
        const auto record_variable_output = [&](const WorkflowOperation &operation, const OperationDefinition &definition,
                                                 const Json &parameters, const Json &result) {
            const auto ids = output_result_ids(result);
            if (ids.empty()) return;
            const auto &path = operation.scope_path;
            const auto marker = path.rfind("/node:");
            variable_outputs.push_back({{"node_id", marker == std::string::npos ? operation.id : path.substr(marker + 6)},
                                        {"scope_path", path}, {"output_result_ids", ids},
                                        {"name", parameters.at("name")},
                                        {"action", definition.variable_action},
                                        {"type", definition.output_ports.front().schema.dump()}});
        };
        std::unordered_set<std::string> completed_control_nodes;
        current_artifacts["$streamfind_conditional_selection"] = Json::object();
        const auto output_context_parameter = [](const OperationDefinition &definition,
                                                 const std::string &port_id,
                                                 const std::string &kind,
                                                 bool single_output) -> const ParameterDefinition * {
            const auto found = std::find_if(definition.parameters.definitions.begin(),
                definition.parameters.definitions.end(), [&](const ParameterDefinition &parameter) {
                    return parameter.output_context_kind == kind &&
                        (parameter.output_context_port == port_id ||
                         (single_output && parameter.output_context_port.empty()));
                });
            return found == definition.parameters.definitions.end() ? nullptr : &*found;
        };
        const auto apply_output_context = [&](Json &reference, const OperationDefinition &definition,
                                              const Json &parameters, const std::string &port_id) {
            if (!reference.is_object()) return;
            const bool single_output = definition.output_ports.size() == 1;
            if (const auto *label_parameter = output_context_parameter(
                    definition, port_id, "label", single_output)) {
                const auto value = parameters.find(label_parameter->name);
                if (value != parameters.end() && value->is_string()) {
                    const auto label = value->get<std::string>();
                    if (!label.empty()) reference["pref_label"] = label;
                }
            }
            if (const auto *definition_parameter = output_context_parameter(
                    definition, port_id, "definition", single_output)) {
                const auto value = parameters.find(definition_parameter->name);
                if (value != parameters.end() && value->is_string() && !value->get<std::string>().empty())
                    reference["definition"] = value->get<std::string>();
            }
        };
        const auto conditional_selection = [&](const std::string &branch_id) -> std::string {
            auto &selections = current_artifacts["$streamfind_conditional_selection"];
            const auto prior = selections.find(branch_id);
            if (prior != selections.end() && prior->is_string())
                return prior->get<std::string>();
            const auto branch = std::find_if(execution_workflow.conditional_runtime.begin(),
                execution_workflow.conditional_runtime.end(), [&](const Json &candidate) {
                    return candidate.is_object() && candidate.value("id", std::string{}) == branch_id;
                });
            if (branch == execution_workflow.conditional_runtime.end())
                throw Error(ErrorCode::WorkflowValidation,
                            "Conditional branch runtime metadata is missing: " + branch_id);
            const auto source_operation = branch->value("condition_operation", std::string{});
            const auto source_port = branch->value("condition_port", std::string{});
            Json condition;
            Json output_reference;
            const auto current_source = current_artifacts.find(source_operation);
            if (current_source != current_artifacts.end() && current_source->is_object()) {
                const auto output = current_source->find(source_port);
                if (output != current_source->end()) output_reference = *output;
                if (output_reference.is_null()) {
                    const auto source = by_id.find(source_operation);
                    if (source != by_id.end()) {
                        const auto *producer = registry.find(source->second->operation);
                        if (producer) {
                            const auto port = std::find_if(
                                producer->definition().output_ports.begin(),
                                producer->definition().output_ports.end(),
                                [&](const OperationDefinition::Port &candidate) {
                                    return candidate.id == source_port;
                                });
                            if (port != producer->definition().output_ports.end()) {
                                for (auto item = current_source->begin(); item != current_source->end(); ++item) {
                                    if (item.key() == port->semantic_contract ||
                                        (item.key().size() > port->id.size() + 1 &&
                                         item.key().ends_with("#" + port->id))) {
                                        output_reference = item.value();
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (output_reference.is_boolean()) condition = output_reference;
            else if (output_reference.is_object() && output_reference.contains("result_id")) {
                WorkflowResultPayloadResolver payload_resolver;
                {
                    std::lock_guard lock(impl_->mutex);
                    payload_resolver = impl_->workflow_result_payload_resolver;
                }
                if (payload_resolver)
                    condition = payload_resolver(output_reference);
            }
            if (condition.is_null() && output_reference.is_object() &&
                output_reference.contains("payload") && !output_reference.at("payload").is_null()) {
                const auto &inline_payload = output_reference.at("payload");
                if (!inline_payload.is_string()) condition = inline_payload;
                else {
                    try { condition = Json::parse(inline_payload.get<std::string>()); }
                    catch (...) { condition = Json(); }
                }
            }
            if (condition.is_null() && output_reference.is_object() &&
                output_reference.contains("result_id")) {
                const auto result_id = output_reference.value("result_id", std::string{});
                for (const auto &artifact : get_result_inventory())
                    if (artifact.value("result_id", std::string{}) == result_id) {
                        const auto payload = artifact.value("payload", Json{});
                        if (!payload.is_string()) condition = payload;
                        else {
                            try { condition = Json::parse(payload.get<std::string>()); }
                            catch (...) { condition = Json(); }
                        }
                        break;
                    }
            }
            if (condition.is_null()) {
                const auto source = by_id.find(source_operation);
                const auto *producer = source == by_id.end()
                    ? nullptr : registry.find(source->second->operation);
                const auto port = producer ? std::find_if(
                    producer->definition().output_ports.begin(),
                    producer->definition().output_ports.end(),
                    [&](const OperationDefinition::Port &candidate) {
                        return candidate.id == source_port;
                    }) : std::vector<OperationDefinition::Port>::const_iterator{};
                if (producer && port != producer->definition().output_ports.end()) {
                    const auto inventory = get_result_inventory();
                    const Json *selected = nullptr;
                    std::string selected_created_at;
                    for (const auto &artifact : inventory) {
                        if (!artifact.is_object() ||
                            artifact.value("producer_instance", std::string{}) != source_operation ||
                            artifact.value("status", std::string{}) != "published") continue;
                        const auto contract = artifact.value("contract_id", std::string{});
                        if (contract != port->semantic_contract && contract != port->id) continue;
                        const auto created_at = artifact.value("created_at", std::string{});
                        if (selected && created_at <= selected_created_at) continue;
                        selected = &artifact;
                        selected_created_at = created_at;
                    }
                    if (selected) {
                        const auto result_id = selected->value("result_id", std::string{});
                        WorkflowResultPayloadResolver payload_resolver;
                        {
                            std::lock_guard lock(impl_->mutex);
                            payload_resolver = impl_->workflow_result_payload_resolver;
                        }
                        if (payload_resolver && !result_id.empty())
                            condition = payload_resolver(Json{{"result_id", result_id},
                                {"representation", selected->value("representation", std::string{})}});
                        else if (selected->contains("payload"))
                            condition = selected->at("payload");
                    }
                }
            }
            if (condition.is_string()) {
                try { condition = Json::parse(condition.get<std::string>()); }
                catch (...) { condition = Json(); }
            }
            if (!condition.is_boolean()) {
                Json available_outputs = Json::array();
                if (current_source != current_artifacts.end() && current_source->is_object())
                    for (auto item = current_source->begin(); item != current_source->end(); ++item)
                        available_outputs.push_back(item.key());
                bool has_payload_resolver = false;
                {
                    std::lock_guard lock(impl_->mutex);
                    has_payload_resolver = static_cast<bool>(impl_->workflow_result_payload_resolver);
                }
                throw Error(ErrorCode::WorkflowValidation,
                            "Conditional branch " + branch_id + " requires a published Boolean condition from " +
                            source_operation + "." + source_port + " (resolved type: " + condition.type_name() +
                            ", reference: " + output_reference.dump() + ", available outputs: " +
                            available_outputs.dump() + ", payload resolver: " +
                            (has_payload_resolver ? std::string("available") : std::string("missing")) + ")");
            }
            const auto selected = condition.get<bool>() ? std::string("true") : std::string("false");
            selections[branch_id] = selected;
            return selected;
        };
        const auto control_input_is_active = [&](const Json &edge) {
            const auto source_id = edge.value("source_operation", std::string{});
            if (!completed_control_nodes.contains(source_id)) return false;
            const auto source = by_id.find(source_id);
            if (source == by_id.end()) return false;
            const auto source_port = edge.value("source_port", std::string{});
            if (source->second->control.is_object() &&
                source->second->control.contains("if_call_id")) {
                const auto branch_id = source->second->control.at("if_call_id").get<std::string>();
                const auto selected = conditional_selection(branch_id);
                return source_port == selected;
            }
            return source_port == "next";
        };
        for (std::size_t index = 0; index < ready.size(); ++index) {
            if (cancelled())
                throw Error(ErrorCode::Cancelled, "Workflow cancellation requested");
            const auto &operation_id = ready[index];
            const auto &operation = *by_id.at(operation_id);
            const auto has_control_input = std::any_of(
                execution_workflow.control_connections.begin(), execution_workflow.control_connections.end(),
                [&](const Json &edge) {
                    return edge.value("target_operation", std::string{}) == operation_id;
                });
            const auto active_control_input = std::any_of(
                execution_workflow.control_connections.begin(), execution_workflow.control_connections.end(),
                [&](const Json &edge) {
                    return edge.value("target_operation", std::string{}) == operation_id &&
                           control_input_is_active(edge);
                });
            bool if_condition_inactive = false;
            if (operation.control.is_object() && operation.control.contains("if_call_id")) {
                const auto branch_id = operation.control.at("if_call_id").get<std::string>();
                const auto branch = std::find_if(execution_workflow.conditional_runtime.begin(),
                    execution_workflow.conditional_runtime.end(), [&](const Json &candidate) {
                        return candidate.is_object() && candidate.value("id", std::string{}) == branch_id;
                    });
                if (branch == execution_workflow.conditional_runtime.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                "Conditional execution metadata is missing: " + branch_id);
                if_condition_inactive = !completed_control_nodes.contains(
                    branch->value("condition_operation", std::string{}));
            }
            if (operation.control.is_object() && operation.control.contains("function_boundary")) {
                if (!has_control_input || active_control_input) completed_control_nodes.insert(operation.id);
                for (const auto &target : outgoing[operation_id])
                    if (--indegree[target] == 0) ready.push_back(target);
                continue;
            }
            if ((has_control_input && !active_control_input) || if_condition_inactive) {
                OperationEventCallback skipped_callback;
                {
                    std::lock_guard lock(impl_->mutex);
                    ensure_active(*impl_);
                    skipped_callback = impl_->operation_event_callback;
                    Connection connection(*impl_);
                    execution_row(connection.get(), workflow.version, index, operation.operation,
                        fingerprint::hash("{}"), Json::object(), "skipped", "");
                }
                const Json skipped_reference{{"status", "skipped"},
                                             {"reason", "execution_input_not_active"}};
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET result_reference = " +
                    detail::sql_quote(skipped_reference.dump()) +
                    "::JSON, error_message = 'execution_input_not_active', completed_at = CURRENT_TIMESTAMP, "
                    "updated_at = CURRENT_TIMESTAMP WHERE step_index = " + std::to_string(index));
                if (skipped_callback)
                    skipped_callback(operation.id, "operation.skipped", skipped_reference);
                executions.push_back({{"operation_id", operation.id}, {"operation", operation.operation},
                    {"status", "skipped"}, {"skip_reason", "execution_input_not_active"}});
                for (const auto &target : outgoing[operation_id])
                    if (--indegree[target] == 0) ready.push_back(target);
                continue;
            }
            if (operation.control.is_object() && operation.control.contains("if_call_id")) {
                const auto branch_id = operation.control.at("if_call_id").get<std::string>();
                OperationEventCallback if_callback;
                {
                    std::lock_guard lock(impl_->mutex);
                    ensure_active(*impl_);
                    impl_->active_operation_id = operation.id;
                    if_callback = impl_->operation_event_callback;
                    Connection connection(*impl_);
                    execution_row(connection.get(), workflow.version, index, operation.operation,
                        fingerprint::hash(branch_id), Json::object(), "completed", "");
                }
                if (if_callback) if_callback(operation.id, "operation.started", Json::object());
                const Json if_result{{"selected_output", conditional_selection(branch_id)}};
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET result_reference = " +
                    detail::sql_quote(if_result.dump()) + "::JSON, updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                    std::to_string(index));
                current_artifacts[operation.id] = if_result;
                completed_control_nodes.insert(operation.id);
                executions.push_back({{"operation_id", operation.id}, {"operation", "if"},
                    {"status", "completed"}, {"result", if_result}});
                if (if_callback) if_callback(operation.id, "operation.completed", if_result);
                {
                    std::lock_guard lock(impl_->mutex);
                    impl_->active_operation_id.clear();
                }
                for (const auto &target : outgoing[operation_id])
                    if (--indegree[target] == 0) ready.push_back(target);
                continue;
            }
            if (operation.control.is_object() && operation.control.contains("for_each_call_id")) {
                const auto loop_id = operation.control.at("for_each_call_id").get<std::string>();
                const auto loop = std::find_if(execution_workflow.for_each_runtime.begin(),
                    execution_workflow.for_each_runtime.end(), [&](const WorkflowForEachRuntime &candidate) {
                        return candidate.id == loop_id;
                    });
                if (loop == execution_workflow.for_each_runtime.end())
                    throw Error(ErrorCode::WorkflowValidation,
                                "Bounded loop runtime metadata is missing: " + loop_id);
                OperationEventCallback loop_callback;
                {
                    std::lock_guard lock(impl_->mutex);
                    ensure_active(*impl_);
                    impl_->active_operation_id = operation.id;
                    loop_callback = impl_->operation_event_callback;
                }
                Json loop_inputs;
                try {
                    loop_inputs = [&]() {
                        WorkflowInputResolver resolver;
                        {
                            std::lock_guard lock(impl_->mutex);
                            resolver = impl_->workflow_input_resolver;
                        }
                        return resolver ? resolver(execution_workflow, operation_id, current_artifacts)
                                        : resolve_workflow_inputs(execution_workflow, operation_id,
                                                                  current_artifacts, &registry);
                    }();
                    if (!loop_inputs.contains("items"))
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " has no resolved items array");
                    auto items = loop_inputs.at("items");
                    if (items.is_object() && items.contains("payload"))
                        items = items.at("payload");
                    if (items.is_string()) {
                        try { items = Json::parse(items.get<std::string>()); }
                        catch (...) { items = Json(); }
                    }
                    if (!items.is_array())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " requires an array payload");
                    if (items.empty())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " received no items; empty_input_policy is fail");
                    if (!loop->key_values.is_null() && loop->key_values.size() != items.size())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " key_values count must match items count");
                    if (items.size() > loop->max_iterations)
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " has " + std::to_string(items.size()) +
                                    " items, exceeding max_iterations=" +
                                    std::to_string(loop->max_iterations));
                    if (loop->operations.empty() ||
                        items.size() > loop->max_work_items / loop->operations.size())
                        throw Error(ErrorCode::WorkflowValidation,
                                    "for_each call " + loop_id + " exceeds max_work_items=" +
                                    std::to_string(loop->max_work_items));
                    const auto keys = workflow_for_each_keys(*loop, items);
                    const auto parameter_hash = fingerprint::hash(fingerprint::canonical_json(
                        Json{{"for_each_call_id", loop_id}, {"inputs", loop_inputs}, {"items", items},
                             {"max_iterations", loop->max_iterations},
                             {"max_work_items", loop->max_work_items},
                             {"key_field", loop->key_field},
                             {"key_values", loop->key_values}}));
                    {
                        std::lock_guard lock(impl_->mutex);
                        ensure_active(*impl_);
                        Connection connection(*impl_);
                        execution_row(connection.get(), workflow.version, index, operation.operation,
                                      parameter_hash, loop_inputs, "running", "");
                    }
                    if (loop_callback)
                        loop_callback(operation.id, "operation.started",
                                      Json{{"item_count", items.size()}, {"loop_id", loop_id}});

                    Json iteration_diagnostics = Json::array();
                    std::map<std::string, Json> final_output_references;
                    const auto json_payload_for = [&](const Json &reference) -> Json {
                        const auto result_id = reference.is_object()
                            ? reference.value("result_id", std::string{}) : std::string{};
                        WorkflowResultPayloadResolver payload_resolver;
                        {
                            std::lock_guard lock(impl_->mutex);
                            payload_resolver = impl_->workflow_result_payload_resolver;
                        }
                        if (!result_id.empty() && payload_resolver)
                            return payload_resolver(reference);
                        if (reference.is_object() && reference.contains("payload")) {
                            const auto payload = reference.at("payload");
                            if (!payload.is_string()) return payload;
                            try { return Json::parse(payload.get<std::string>()); }
                            catch (...) { return payload; }
                        }
                        if (result_id.empty()) return reference;
                        const auto inventory = get_result_inventory();
                        const auto artifact = std::find_if(inventory.begin(), inventory.end(),
                            [&](const Json &candidate) {
                                return candidate.is_object() &&
                                       candidate.value("result_id", std::string{}) == result_id;
                            });
                        if (artifact == inventory.end() || !artifact->contains("payload"))
                            throw Error(ErrorCode::MethodExecution,
                                        "for_each body JSON output payload is unavailable: " + result_id);
                        const auto payload = artifact->at("payload");
                        if (!payload.is_string()) return payload;
                        try { return Json::parse(payload.get<std::string>()); }
                        catch (...) { return payload; }
                    };
                    for (std::size_t item_index = 0; item_index < items.size(); ++item_index) {
                        if (cancelled())
                            throw Error(ErrorCode::Cancelled, "Workflow cancellation requested during for_each");
                        const auto &item = items.at(item_index);
                        const auto &key = keys.at(item_index);
                        std::map<std::string, std::string> scoped_ids;
                        std::vector<WorkflowOperation> scoped_operations;
                        scoped_operations.reserve(loop->operations.size());
                        for (const auto &template_operation : loop->operations) {
                            auto scoped_operation = workflow_iteration_operation(template_operation, item_index, key);
                            scoped_ids.emplace(template_operation.id, scoped_operation.id);
                            scoped_operations.push_back(std::move(scoped_operation));
                        }
                        std::map<std::string, std::size_t> body_indegree;
                        std::map<std::string, std::vector<std::string>> body_outgoing;
                        for (const auto &body_operation : scoped_operations)
                            body_indegree[body_operation.id] = 0;
                        std::vector<WorkflowConnection> scoped_connections;
                        scoped_connections.reserve(loop->connections.size());
                        for (auto input = loop->inputs.begin(); input != loop->inputs.end(); ++input) {
                            const auto input_id = input.key();
                            for (const auto &target : input.value()) {
                                WorkflowConnection boundary;
                                boundary.source_operation = loop_id;
                                boundary.source_port = std::string("input:") + input_id;
                                boundary.target_operation = scoped_ids.at(
                                    target.at("operation_id").get<std::string>());
                                boundary.target_port = target.at("target_port").get<std::string>();
                                scoped_connections.push_back(std::move(boundary));
                            }
                        }
                        for (const auto &template_connection : loop->connections) {
                            auto scoped_connection = template_connection;
                            scoped_connection.source_operation = scoped_ids.at(template_connection.source_operation);
                            scoped_connection.target_operation = scoped_ids.at(template_connection.target_operation);
                            body_outgoing[scoped_connection.source_operation].push_back(
                                scoped_connection.target_operation);
                            ++body_indegree[scoped_connection.target_operation];
                            scoped_connections.push_back(std::move(scoped_connection));
                        }
                        for (const auto &template_edge : loop->control_connections) {
                            auto edge = template_edge;
                            edge["source_operation"] = scoped_ids.at(
                                template_edge.at("source_operation").get<std::string>());
                            edge["target_operation"] = scoped_ids.at(
                                template_edge.at("target_operation").get<std::string>());
                            const auto source_id = edge.at("source_operation").get<std::string>();
                            const auto target_id = edge.at("target_operation").get<std::string>();
                            body_outgoing[source_id].push_back(target_id);
                            ++body_indegree[target_id];
                        }
                        for (const auto &dependency : loop->execution_dependencies) {
                            const auto &source_id = scoped_ids.at(dependency.source_operation);
                            const auto &target_id = scoped_ids.at(dependency.target_operation);
                            body_outgoing[source_id].push_back(target_id);
                            ++body_indegree[target_id];
                        }
                        Json iteration_artifacts = current_artifacts;
                        iteration_artifacts[loop_id] = {
                            {"input:item", item}, {"input:index", item_index}, {"input:key", key}};
                        for (auto input = loop->inputs.begin(); input != loop->inputs.end(); ++input) {
                            const auto input_id = input.key();
                            if (input_id == "item" || input_id == "index" || input_id == "key") continue;
                            if (!loop_inputs.contains(input_id))
                                throw Error(ErrorCode::WorkflowValidation,
                                            "for_each call " + loop_id + " has no resolved capture " + input_id);
                            auto captured = loop_inputs.at(input_id);
                            const bool array_capture = loop->input_schemas.contains(input_id) &&
                                loop->input_schemas.at(input_id).value("type", std::string{}) == "array";
                            if (!array_capture && captured.is_object() &&
                                captured.value("representation", captured.value("kind", std::string{})) == "json")
                                captured = json_payload_for(captured);
                            iteration_artifacts[loop_id]["input:" + input_id] = std::move(captured);
                        }
                        Workflow nested_workflow = execution_workflow;
                        nested_workflow.operations = scoped_operations;
                        nested_workflow.connections = scoped_connections;
                        nested_workflow.execution_dependencies.clear();
                        nested_workflow.conditional_runtime = Json::array();
                        nested_workflow.for_each_runtime.clear();
                        std::vector<std::string> body_ready;
                        for (const auto &[node_id, degree] : body_indegree)
                            if (degree == 0) body_ready.push_back(node_id);
                        std::map<std::string, const WorkflowOperation *> body_by_id;
                        for (const auto &body_operation : scoped_operations)
                            body_by_id.emplace(body_operation.id, &body_operation);
                        Json body_results = Json::array();
                        std::unordered_set<std::string> completed_body_controls;
                        std::size_t body_completed = 0;
                        for (std::size_t body_index = 0; body_index < body_ready.size(); ++body_index) {
                            if (cancelled())
                                throw Error(ErrorCode::Cancelled,
                                            "Workflow cancellation requested during for_each body");
                            const auto &body_id = body_ready[body_index];
                            const auto &body_operation = *body_by_id.at(body_id);
                            const bool has_body_control = std::any_of(loop->control_connections.begin(),
                                loop->control_connections.end(), [&](const Json &edge) {
                                    return scoped_ids.at(edge.at("target_operation").get<std::string>()) == body_id;
                                });
                            const bool active_body_control = std::any_of(loop->control_connections.begin(),
                                loop->control_connections.end(), [&](const Json &edge) {
                                    return scoped_ids.at(edge.at("target_operation").get<std::string>()) == body_id &&
                                        completed_body_controls.contains(scoped_ids.at(
                                            edge.at("source_operation").get<std::string>()));
                                });
                            if ((has_body_control && !active_body_control) ||
                                (body_operation.control.is_object() && body_operation.control.contains("function_boundary"))) {
                                if (!has_body_control || active_body_control) completed_body_controls.insert(body_id);
                                ++body_completed;
                                for (const auto &target : body_outgoing[body_id])
                                    if (--body_indegree[target] == 0) body_ready.push_back(target);
                                continue;
                            }
                            const auto *body_executor = registry.find(body_operation.operation);
                            if (!body_executor)
                                throw Error(ErrorCode::WorkflowValidation,
                                            "Unknown for_each body operation: " + body_operation.operation);
                            auto body_inputs = [&]() {
                                WorkflowInputResolver resolver;
                                {
                                    std::lock_guard lock(impl_->mutex);
                                    resolver = impl_->workflow_input_resolver;
                                }
                                return resolver ? resolver(nested_workflow, body_id, iteration_artifacts)
                                                : resolve_workflow_inputs(nested_workflow, body_id,
                                                                          iteration_artifacts, &registry);
                            }();
                            for (const auto &connection : nested_workflow.connections) {
                                if (connection.target_operation != body_id ||
                                    connection.target_port.rfind("parameter:", 0) != 0 ||
                                    body_inputs.contains(connection.target_port))
                                    continue;
                                const auto source = iteration_artifacts.find(connection.source_operation);
                                if (source == iteration_artifacts.end() || !source->is_object()) continue;
                                const auto emitted = source->find(connection.source_port);
                                if (emitted != source->end()) body_inputs[connection.target_port] = *emitted;
                            }
                            Json body_parameters = body_operation.parameters.values;
                            for (const auto &[name, value] : body_inputs.items())
                                if (name.rfind("parameter:", 0) == 0)
                                    body_parameters[name.substr(std::string("parameter:").size())] = value;
                            const auto resolved_parameters = body_executor->resolve_parameters(body_parameters);
                            auto runner_inputs = body_inputs;
                            runner_inputs["$streamfind_scope_path"] = body_operation.scope_path;
                            runner_inputs["$streamfind_node_number"] = body_operation.node_number;
                            runner_inputs["$streamfind_iteration"] = {
                                {"index", item_index}, {"key", key}, {"loop_id", loop_id}};
                            const auto cache_key = body_executor->definition().cacheable
                                ? fingerprint::operation(body_operation.operation, body_id,
                                    body_executor->definition().version, resolved_parameters, body_inputs)
                                : std::string{};
                            if (loop_callback)
                                loop_callback(body_id, "operation.started",
                                    Json{{"scope_path", body_operation.scope_path},
                                         {"iteration_index", item_index}, {"iteration_key", key}});
                            const bool is_loop_output = std::any_of(
                                loop->outputs.begin(), loop->outputs.end(), [&](const auto &output) {
                                    return scoped_ids.at(output.value("operation_id", std::string{})) == body_id;
                                });
                            auto body_result = is_variable(body_executor->definition())
                                ? run_variable(body_executor->definition(), resolved_parameters, body_inputs, body_id)
                                : runner(body_operation.operation, resolved_parameters,
                                    body_id, runner_inputs, cache_key,
                                    body_outgoing[body_id].empty() || is_loop_output);
                            completed_body_controls.insert(body_id);
                            if (body_result.contains("emitted_results") &&
                                body_result.at("emitted_results").is_object()) {
                                for (auto &[output_port, reference] : body_result["emitted_results"].items()) {
                                    const auto declared = std::find_if(
                                        body_executor->definition().output_ports.begin(),
                                        body_executor->definition().output_ports.end(),
                                        [&](const OperationDefinition::Port &port) {
                                            return output_port == port.id || output_port == port.semantic_contract ||
                                                (output_port.size() > port.id.size() + 1 &&
                                                 output_port.ends_with("#" + port.id));
                                        });
                                    if (declared != body_executor->definition().output_ports.end())
                                        apply_output_context(reference, body_executor->definition(),
                                                             resolved_parameters, declared->id);
                                }
                            }
                            if (body_result.contains("emitted_results") &&
                                body_result.at("emitted_results").is_object())
                                iteration_artifacts[body_id] = body_result.at("emitted_results");
                            if (is_variable(body_executor->definition()))
                                record_variable_output(body_operation, body_executor->definition(), resolved_parameters, body_result);
                            body_results.push_back({{"operation_id", body_id},
                                {"operation", body_operation.operation},
                                {"scope_path", body_operation.scope_path},
                                {"status", body_result.value("status", std::string{"completed"})}});
                            if (loop_callback) {
                                Json event{{"scope_path", body_operation.scope_path},
                                           {"iteration_index", item_index}, {"iteration_key", key}};
                                if (body_result.contains("emitted_results") &&
                                    body_result.at("emitted_results").is_object()) {
                                    event["output_result_ids"] = output_result_ids(body_result);
                                    if (is_variable(body_executor->definition())) event["variable_output"] = true;
                                    event["loop_node_id"] = operation.id;
                                    event["local_node_id"] = body_operation.scope_path.substr(
                                        body_operation.scope_path.rfind("/node:") + 6);
                                }
                                loop_callback(body_id, "operation.completed", event);
                            }
                            ++body_completed;
                            for (const auto &target : body_outgoing[body_id])
                                if (--body_indegree[target] == 0) body_ready.push_back(target);
                        }
                        if (body_completed != scoped_operations.size())
                            throw Error(ErrorCode::WorkflowValidation,
                                        "for_each body contains a dependency cycle");
                        Json iteration_outputs = Json::object();
                        Json iteration_output_result_ids = Json::object();
                        for (auto output = loop->outputs.begin(); output != loop->outputs.end(); ++output) {
                            const auto output_id = output.key();
                            const auto scoped_output_operation = scoped_ids.at(
                                output.value().at("operation_id").get<std::string>());
                            const auto output_results = iteration_artifacts.find(scoped_output_operation);
                            const auto output_port = output.value().at("source_port").get<std::string>();
                            if (output_results == iteration_artifacts.end() ||
                                !output_results->is_object() || !output_results->contains(output_port))
                                throw Error(ErrorCode::MethodExecution,
                                    "for_each body did not publish output " + output_id);
                            auto reference = output_results->at(output_port);
                            if (reference.is_object() && reference.contains("result_id") &&
                                reference.at("result_id").is_string())
                                iteration_output_result_ids[output_id] = reference.at("result_id");
                            const auto body_schema = output.value().value("schema", Json::object());
                            final_output_references[output_id] = reference;
                            if (body_schema.value("type", std::string{}) == "table") {
                                if (!reference.is_object())
                                    throw Error(ErrorCode::MethodExecution,
                                                "for_each table output " + output_id + " has no result reference");
                                const auto result_id = reference.value("result_id", std::string{});
                                if (result_id.empty())
                                    throw Error(ErrorCode::MethodExecution,
                                                "for_each table output " + output_id + " has no result ID");
                                iteration_outputs[output_id] = {{"result_id", result_id}};
                            } else if (body_schema.value("type", std::string{}) == "array" &&
                                       reference.is_object() && reference.contains("result_id")) {
                                iteration_outputs[output_id] = {{"result_id", reference.at("result_id")}};
                            } else {
                                const auto payload = json_payload_for(reference);
                                iteration_outputs[output_id] = payload;
                            }
                        }
                        iteration_diagnostics.push_back({{"index", item_index}, {"key", key},
                            {"status", "completed"}, {"operations", std::move(body_results)},
                            {"outputs", std::move(iteration_outputs)}});
                        if (loop_callback)
                            loop_callback(operation.id, "workflow.iteration.progress",
                                Json{{"completed_iterations", item_index + 1},
                                     {"total_iterations", items.size()}, {"iteration_key", key},
                                     {"output_result_ids", iteration_output_result_ids}});
                    }
                    if (cancelled())
                        throw Error(ErrorCode::Cancelled,
                                    "Workflow cancellation requested before for_each completion");
                    Json emitted_outputs = Json::object();
                    Json output_result_ids = Json::object();
                    for (auto output = loop->outputs.begin(); output != loop->outputs.end(); ++output) {
                        const auto output_id = output.key();
                        const auto final_reference = final_output_references.find(output_id);
                        if (final_reference == final_output_references.end())
                            throw Error(ErrorCode::MethodExecution,
                                        "for_each did not produce output " + output_id);
                        emitted_outputs[output_id] = final_reference->second;
                        if (final_reference->second.is_object() &&
                            final_reference->second.contains("result_id") &&
                            final_reference->second.at("result_id").is_string())
                            output_result_ids[output_id] = final_reference->second.at("result_id");
                    }
                    Json loop_result{{"status", "completed"},
                                     {"emitted_results", emitted_outputs},
                                     {"iterations", std::move(iteration_diagnostics)}};
                    {
                        std::lock_guard lock(impl_->mutex);
                        ensure_active(*impl_);
                        Connection connection(*impl_);
                        execution_row(connection.get(), workflow.version, index, operation.operation,
                                      parameter_hash, loop_inputs, "completed", "");
                    }
                    execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET result_reference = " +
                                detail::sql_quote(loop_result.at("emitted_results").dump()) +
                                "::JSON, updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                                std::to_string(index));
                    current_artifacts[operation.id] = loop_result.at("emitted_results");
                    completed_control_nodes.insert(operation.id);
                    executions.push_back({{"operation_id", operation.id}, {"operation", "for_each"},
                                          {"inputs", loop_inputs}, {"result", loop_result}});
                    if (loop_callback)
                        loop_callback(operation.id, "operation.completed",
                                      Json{{"iteration_count", items.size()},
                                           {"output_result_ids", output_result_ids}});
                    {
                        std::lock_guard lock(impl_->mutex);
                        impl_->active_operation_id.clear();
                    }
                    for (const auto &target : outgoing[operation_id])
                        if (--indegree[target] == 0) ready.push_back(target);
                    continue;
                } catch (const Error &error) {
                    if (loop_callback)
                        loop_callback(operation.id, "operation.failed", Json{{"message", error.what()}});
                    {
                        std::lock_guard lock(impl_->mutex);
                        impl_->active_operation_id.clear();
                    }
                    const auto status = error.code() == ErrorCode::Cancelled ? "cancelled" : "failed";
                    execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET status = " +
                                detail::sql_quote(status) + ", error_message = " +
                                detail::sql_quote(error.what()) +
                                ", updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                                std::to_string(index));
                    throw;
                } catch (const std::exception &error) {
                    if (loop_callback)
                        loop_callback(operation.id, "operation.failed", Json{{"message", error.what()}});
                    {
                        std::lock_guard lock(impl_->mutex);
                        impl_->active_operation_id.clear();
                    }
                    execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET status = 'failed', error_message = " +
                                detail::sql_quote(error.what()) +
                                ", updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                                std::to_string(index));
                    throw;
                }
            }
            OperationEventCallback event_callback;
            {
                std::lock_guard lock(impl_->mutex);
                ensure_active(*impl_);
                impl_->active_operation_id = operation.id;
                event_callback = impl_->operation_event_callback;
            }
            if (event_callback) event_callback(operation.id, "operation.started", Json::object());
            const auto *executor = registry.find(operation.operation);
            if (!executor)
                throw Error(ErrorCode::WorkflowValidation,
                            "Unknown workflow operation: " + operation.operation);
            auto inputs = [&]() {
                WorkflowInputResolver resolver;
                {
                    std::lock_guard lock(impl_->mutex);
                    resolver = impl_->workflow_input_resolver;
                }
                return resolver ? resolver(execution_workflow, operation_id, current_artifacts)
                                : resolve_workflow_inputs(execution_workflow, operation_id,
                                                          current_artifacts, &registry);
            }();
            // The graph's current run is authoritative while node outputs are
            // being produced. Pipeline mode registers retained results when
            // the run reaches a terminal state.
            for (const auto &connection : execution_workflow.connections) {
                if (connection.target_operation != operation_id) continue;
                if (connection.target_port.rfind("parameter:", 0) == 0 &&
                    inputs.contains(connection.target_port)) continue;
                const auto source = current_artifacts.find(connection.source_operation);
                if (source == current_artifacts.end() || !source->is_object()) continue;
                const auto output = source->find(connection.source_port);
                if (output != source->end() && !inputs.contains(connection.target_port))
                    inputs[connection.target_port] = *output;
            }
            Json effective_parameters = operation.parameters.values;
            for (auto it = inputs.begin(); it != inputs.end(); ++it) {
                if (it.key().rfind("parameter:", 0) != 0) continue;
                effective_parameters[it.key().substr(std::string("parameter:").size())] = it.value();
            }
            const auto resolved_parameters = executor->resolve_parameters(effective_parameters);
            const auto parameter_hash = fingerprint::hash(fingerprint::canonical_json(resolved_parameters));
            const auto cache_key = executor->definition().cacheable
                ? fingerprint::operation(operation.operation, operation.id, executor->definition().version,
                                         resolved_parameters, inputs)
                : std::string{};
            const auto cached_artifacts = [&]() {
                if (cache_key.empty()) return Json::array();
                ResultCacheLookup cache_lookup;
                {
                    std::lock_guard lock(impl_->mutex);
                    cache_lookup = impl_->result_cache_lookup;
                }
                if (cache_lookup)
                    return cache_lookup(cache_key);
                return query_json(
                "SELECT cached.output_port_id, cached.result_id, CAST(inventory.payload AS VARCHAR) AS payload "
                "FROM RESULT_CACHE_OUTPUT AS cached "
                "JOIN RESULT_CACHE AS cache ON cache.fingerprint = cached.fingerprint "
                "JOIN RESULT_REGISTRY AS inventory ON inventory.result_id = cached.result_id "
                "WHERE cached.fingerprint = " + detail::sql_quote(cache_key) +
                " AND cache.status = 'complete' AND inventory.status = 'published' "
                " AND NOT EXISTS (SELECT 1 FROM RESULT_REGISTRY AS newer "
                "WHERE newer.producer_instance = inventory.producer_instance "
                "AND newer.contract_id = inventory.contract_id AND newer.status = 'published' "
                "AND (CAST(newer.workflow_revision AS INTEGER) > CAST(inventory.workflow_revision AS INTEGER) "
                "OR (CAST(newer.workflow_revision AS INTEGER) = CAST(inventory.workflow_revision AS INTEGER) "
                "AND newer.created_at > inventory.created_at))) "
                "ORDER BY cached.output_port_id, cached.ordinal");
            }();
            {
                std::lock_guard lock(impl_->mutex);
                ensure_active(*impl_);
                Connection connection(*impl_);
                execution_row(connection.get(), workflow.version, index, operation.operation,
                              parameter_hash, inputs, "running", cache_key);
            }
            try {
            bool complete_cached_outputs = !cached_artifacts.empty();
            for (const auto &port : executor->definition().output_ports) {
                if (port.optional)
                    continue;
                const bool present = std::any_of(cached_artifacts.begin(), cached_artifacts.end(),
                                                 [&](const Json &artifact) {
                                                     const auto output_port = artifact.value("output_port_id", "");
                                                     return output_port == port.id || output_port == port.semantic_contract ||
                                                            (output_port.size() > port.id.size() + 1 &&
                                                             output_port.ends_with("#" + port.id));
                                                 });
                if (!present) {
                    complete_cached_outputs = false;
                    break;
                }
            }
            if (complete_cached_outputs) {
                Json cached_result = {{"emitted_results", Json::object()}};
                for (const auto &artifact : cached_artifacts) {
                    const auto output_port = artifact.value("output_port_id", artifact.value("contract_id", ""));
                    const auto declared_port = std::find_if(
                        executor->definition().output_ports.begin(), executor->definition().output_ports.end(),
                        [&](const auto &port) {
                            return output_port == port.id || output_port == port.semantic_contract ||
                                   (output_port.size() > port.id.size() + 1 && output_port.ends_with("#" + port.id));
                        });
                    if (declared_port == executor->definition().output_ports.end()) continue;
                    Json reference = artifact.contains("result_id")
                        ? Json{{"result_id", artifact.value("result_id", "")},
                               {"payload_ref", artifact.value("payload_ref", "")}}
                        : Json{{"result_id", artifact.value("result_id", "")}};
                    reference["contract_id"] = artifact.value("contract_id", artifact.value("output_port_id", ""));
                    reference["representation"] = artifact.value("representation", "");
                    const auto payload_value = artifact.find("payload");
                    const auto payload = payload_value != artifact.end() && payload_value->is_string()
                        ? payload_value->get<std::string>() : std::string{};
                    if (!payload.empty() && payload != "null")
                        reference["payload"] = parse_json(payload, "cached result payload");
                    apply_output_context(reference, executor->definition(), effective_parameters,
                                         declared_port->id);
                    cached_result["emitted_results"][output_port] = std::move(reference);
                }
                bool service_cache = false;
                {
                    std::lock_guard lock(impl_->mutex);
                    service_cache = static_cast<bool>(impl_->result_cache_lookup);
                }
                if (!service_cache)
                    execute_sql("UPDATE RESULT_CACHE SET last_used_at = CURRENT_TIMESTAMP WHERE fingerprint = " +
                                detail::sql_quote(cache_key));
                {
                    std::lock_guard lock(impl_->mutex);
                    ensure_active(*impl_);
                    Connection connection(*impl_);
                    execution_row(connection.get(), workflow.version, index, operation.operation,
                                  parameter_hash, inputs, "completed", cache_key);
                }
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET result_reference = " +
                            detail::sql_quote(cached_result.at("emitted_results").dump()) +
                            " WHERE step_index = " + std::to_string(index));
                log_operation("operation.cache_reused (" + operation.operation + "): Reused cached artifacts; operation execution skipped.");
                if (event_callback) event_callback(operation.id, "operation.completed", Json{{"cache_hit", true}});
                {
                    std::lock_guard lock(impl_->mutex);
                    impl_->active_operation_id.clear();
                }
                executions.push_back({{"operation_id", operation.id},
                                      {"operation", operation.operation},
                                      {"inputs", inputs}, {"result", cached_result}, {"cache_hit", true}});
                for (const auto &artifact : cached_artifacts) {
                    const auto output_port = artifact.value("output_port_id", artifact.value("contract_id", ""));
                    const auto declared_port = std::find_if(
                        executor->definition().output_ports.begin(), executor->definition().output_ports.end(),
                        [&](const auto &port) {
                            return output_port == port.id || output_port == port.semantic_contract ||
                                   (output_port.size() > port.id.size() + 1 && output_port.ends_with("#" + port.id));
                        });
                    if (declared_port == executor->definition().output_ports.end()) continue;
                    Json reference = artifact.contains("result_id")
                        ? Json{{"result_id", artifact.value("result_id", "")},
                               {"payload_ref", artifact.value("payload_ref", "")},
                               {"contract_id", artifact.value("contract_id", output_port)},
                               {"representation", artifact.value("representation", "")}}
                        : Json(artifact.value("result_id", ""));
                    apply_output_context(reference, executor->definition(), effective_parameters,
                                         declared_port->id);
                    current_artifacts[operation.id][output_port] = std::move(reference);
                }
                completed_control_nodes.insert(operation.id);
                for (const auto &target : outgoing[operation_id])
                    if (--indegree[target] == 0) ready.push_back(target);
                continue;
            }
            auto runner_inputs = inputs;
            runner_inputs["$streamfind_node_number"] = operation.node_number;
            if (!operation.scope_path.empty())
                runner_inputs["$streamfind_scope_path"] = operation.scope_path;
            auto result = is_variable(executor->definition())
                ? run_variable(executor->definition(), resolved_parameters, inputs, operation.id)
                : runner(operation.operation, effective_parameters, operation.id,
                         runner_inputs, cache_key, outgoing[operation_id].empty());
            if (result.contains("emitted_results") && result.at("emitted_results").is_object()) {
                for (auto &[output_port, reference] : result["emitted_results"].items()) {
                    const auto declared = std::find_if(
                        executor->definition().output_ports.begin(), executor->definition().output_ports.end(),
                        [&](const OperationDefinition::Port &port) {
                            return output_port == port.id || output_port == port.semantic_contract ||
                                (output_port.size() > port.id.size() + 1 &&
                                 output_port.ends_with("#" + port.id));
                        });
                    if (declared != executor->definition().output_ports.end())
                        apply_output_context(reference, executor->definition(), effective_parameters, declared->id);
                }
            }
            if (!cache_key.empty() && result.contains("emitted_results") && result.at("emitted_results").is_object()) {
                bool complete_outputs = true;
                for (const auto &port : executor->definition().output_ports) {
                    if (port.optional) continue;
                    bool present = false;
                    for (const auto &[output_port, artifact] : result.at("emitted_results").items()) {
                        static_cast<void>(artifact);
                        if (output_port == port.id || output_port == port.semantic_contract) {
                            present = true;
                            break;
                        }
                    }
                    if (!present) { complete_outputs = false; break; }
                }
                bool service_cache = false;
                {
                    std::lock_guard lock(impl_->mutex);
                    service_cache = static_cast<bool>(impl_->result_cache_lookup);
                }
                if (complete_outputs && !service_cache)
                    execute_sql("INSERT OR REPLACE INTO RESULT_CACHE (fingerprint, operation_id, status, last_used_at) VALUES (" +
                                detail::sql_quote(cache_key) + ", " + detail::sql_quote(operation.operation) +
                                ", 'complete', CURRENT_TIMESTAMP)");
                else if (!service_cache) {
                    execute_sql("DELETE FROM RESULT_CACHE_OUTPUT WHERE fingerprint = " + detail::sql_quote(cache_key));
                    execute_sql("DELETE FROM RESULT_CACHE WHERE fingerprint = " + detail::sql_quote(cache_key));
                }
                int ordinal = 0;
                for (const auto &[output_port, artifact] : result.at("emitted_results").items()) {
                    const auto result_id = artifact.value("result_id", std::string{});
                    if (!complete_outputs || result_id.empty() || service_cache) continue;
                    execute_sql("INSERT OR REPLACE INTO RESULT_CACHE_OUTPUT (fingerprint, output_port_id, ordinal, result_id) VALUES (" +
                                detail::sql_quote(cache_key) + ", " + detail::sql_quote(output_port) + ", " +
                                std::to_string(ordinal++) + ", " + detail::sql_quote(result_id) + ")");
                }
            }
            {
                std::lock_guard lock(impl_->mutex);
                ensure_active(*impl_);
                Connection connection(*impl_);
                execution_row(connection.get(), workflow.version, index, operation.operation,
                              parameter_hash, inputs, "completed", cache_key);
            }
            if (result.contains("emitted_results") && result.at("emitted_results").is_object())
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET result_reference = " +
                            detail::sql_quote(result.at("emitted_results").dump()) +
                            " WHERE step_index = " + std::to_string(index));
            if (is_variable(executor->definition()))
                record_variable_output(operation, executor->definition(), resolved_parameters, result);
            executions.push_back({{"operation_id", operation.id},
                                  {"operation", operation.operation},
                                  {"inputs", inputs}, {"result", result}});
            if (event_callback) {
                Json event{{"cache_hit", false}};
                if (is_variable(executor->definition())) {
                    event["output_result_ids"] = output_result_ids(result);
                    event["scope_path"] = operation.scope_path;
                    event["variable_output"] = true;
                }
                event_callback(operation.id, "operation.completed", event);
            }
            {
                std::lock_guard lock(impl_->mutex);
                impl_->active_operation_id.clear();
            }
            if (result.contains("emitted_results") && result.at("emitted_results").is_object())
                for (const auto &[output_port, artifact] : result.at("emitted_results").items())
                    current_artifacts[operation.id][output_port] = artifact;
            completed_control_nodes.insert(operation.id);
            for (const auto &target : outgoing[operation_id])
                if (--indegree[target] == 0) ready.push_back(target);
            } catch (const std::exception &error) {
                if (event_callback) event_callback(operation.id, "operation.failed", Json{{"message", error.what()}});
                {
                    std::lock_guard lock(impl_->mutex);
                    impl_->active_operation_id.clear();
                }
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET status = 'failed', error_message = " +
                            detail::sql_quote(error.what()) + ", updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                            std::to_string(index));
                throw;
            } catch (...) {
                if (event_callback) event_callback(operation.id, "operation.failed", Json{{"message", "unknown workflow step failure"}});
                {
                    std::lock_guard lock(impl_->mutex);
                    impl_->active_operation_id.clear();
                }
                execute_sql("UPDATE WORKFLOW_EXECUTION_STEP SET status = 'failed', error_message = 'unknown workflow step failure', updated_at = CURRENT_TIMESTAMP WHERE step_index = " +
                            std::to_string(index));
                throw;
            }
        }
        const auto boundary_count = std::count_if(execution_workflow.operations.begin(),
            execution_workflow.operations.end(), [](const WorkflowOperation &operation) {
                return operation.control.contains("function_boundary");
            });
        if (executions.size() + static_cast<std::size_t>(boundary_count) != execution_workflow.operations.size())
            throw Error(ErrorCode::WorkflowValidation,
                        "Workflow operation graph could not be scheduled");
        execute_sql("UPDATE WORKFLOW_EXECUTION SET status = CASE WHEN process_id IS NULL OR process_id = '' "
                    "THEN 'completed' ELSE status END, result_reference = " +
                    detail::sql_quote(variable_outputs.dump()));
        return {{"status", "completed"}, {"operations", executions}};
    }

    Json Project::run_worker(const std::string &worker_id, const OperationRegistry &registry,
                             OperationRunner runner, const std::atomic_bool *cancellation)
    {
        WorkflowExecutionManager manager(*this);
        manager.scheduler_tick(worker_id);
        try
        {
            run_operation_graph(registry, std::move(runner), cancellation);
            manager.release_worker(worker_id, ExecutionState::completed);
        }
        catch (const std::exception &error)
        {
            try
            {
                execute_sql("UPDATE WORKFLOW_EXECUTION SET error = " + detail::sql_quote(error.what()) + ", updated_at = CURRENT_TIMESTAMP");
                const bool cancelled = cancellation ? cancellation->load(std::memory_order_relaxed) : cancellation_requested();
                manager.release_worker(worker_id, cancelled ? ExecutionState::cancelled : ExecutionState::failed);
            }
            catch (...)
            {
            }
            throw;
        }
        return manager.current();
    }

    void Project::set_operation_log_callback(OperationLogCallback callback)
    {
        std::lock_guard lock(impl_->mutex);
        impl_->operation_log_callback = std::move(callback);
    }

    void Project::set_operation_event_callback(OperationEventCallback callback)
    {
        std::lock_guard lock(impl_->mutex);
        impl_->operation_event_callback = std::move(callback);
    }

    void Project::set_result_cache_lookup(ResultCacheLookup callback)
    {
        std::lock_guard lock(impl_->mutex);
        impl_->result_cache_lookup = std::move(callback);
    }

    void Project::set_workflow_input_resolver(WorkflowInputResolver callback)
    {
        std::lock_guard lock(impl_->mutex);
        impl_->workflow_input_resolver = std::move(callback);
    }

    void Project::set_workflow_result_payload_resolver(WorkflowResultPayloadResolver callback)
    {
        std::lock_guard lock(impl_->mutex);
        impl_->workflow_result_payload_resolver = std::move(callback);
    }

    bool Project::cancellation_requested() const noexcept
    {
        timing::Scope timing_scope("cancellation_check");
        try {
            const auto execution = WorkflowExecutionManager(*const_cast<Project *>(this)).current();
            return execution.value("status", std::string{}) == "cancelling";
        } catch (...) {
            return false;
        }
    }

    void Project::log_operation(std::string_view message) const
    {
        OperationLogCallback callback;
        std::string operation_id;
        {
            std::lock_guard lock(impl_->mutex);
            callback = impl_->operation_log_callback;
            operation_id = impl_->active_operation_id;
        }
        if (callback) callback(operation_id, message);
    }

    void Project::close() noexcept
    {
        if (impl_)
        {
            std::lock_guard lock(impl_->mutex);
            impl_->closed = true;
            if (impl_->database) duckdb_close(&impl_->database);
        }
    }

    namespace detail
    {
        const char *execution_state_name(ExecutionState state)
        {
            switch (state)
            {
            case ExecutionState::queued:
                return "queued";
            case ExecutionState::running:
                return "running";
            case ExecutionState::cancelling:
                return "cancelling";
            case ExecutionState::cancelled:
                return "cancelled";
            case ExecutionState::completed:
                return "completed";
            case ExecutionState::failed:
                return "failed";
            case ExecutionState::interrupted:
                return "interrupted";
            }
            throw Error(ErrorCode::InvalidArgument, "unknown execution state");
        }

        ExecutionState execution_state(const std::string &value)
        {
            if (value == "queued")
                return ExecutionState::queued;
            if (value == "running")
                return ExecutionState::running;
            if (value == "cancelling")
                return ExecutionState::cancelling;
            if (value == "cancelled")
                return ExecutionState::cancelled;
            if (value == "completed")
                return ExecutionState::completed;
            if (value == "failed")
                return ExecutionState::failed;
            if (value == "interrupted")
                return ExecutionState::interrupted;
            throw Error(ErrorCode::InvalidArgument, "unknown execution state: " + value);
        }

        void update_run_history_for_terminal(ProjectTableStore &tables,
                                             const std::string &launch_id,
                                             const std::string &outcome)
        {
            if (launch_id.empty()) return;
            const auto safe_diagnostic = outcome == "failed" || outcome == "interrupted"
                ? "'Workflow execution did not complete successfully.'" : "NULL";
            tables.execute("UPDATE PROJECT_RUN_HISTORY SET outcome = " + sql_quote(outcome) +
                ", finished_at = CURRENT_TIMESTAMP, redacted_error = " + safe_diagnostic +
                " WHERE launch_id = " + sql_quote(launch_id) + " AND outcome IN ('queued', 'running', 'cancelling')");
            const auto rows = tables.query("SELECT schedule_id, generation, occurrence_key FROM PROJECT_RUN_HISTORY WHERE launch_id = " + sql_quote(launch_id));
            if (rows.empty() || rows.front().at("schedule_id").is_null()) return;
            const auto schedule_id = rows.front().at("schedule_id").get<std::string>();
            const auto generation = std::stoll(rows.front().at("generation").get<std::string>());
            const auto occurrence_key = rows.front().at("occurrence_key").get<std::string>();
            const auto occurrence_id = schedule_id + ":" + std::to_string(generation) + ":" + occurrence_key;
            const auto schedule_states = tables.query("SELECT definition, retry_count, active_occurrence_id FROM PROJECT_SCHEDULE_STATE WHERE schedule_id = " +
                sql_quote(schedule_id) + " AND generation = " + std::to_string(generation));
            bool retry = false;
            bool after_completion = false;
            int retry_delay = 30;
            Json stored_definition = Json::object();
            Json desired_definition = Json::object();
            bool scheduler_enabled = false;
            if (!schedule_states.empty()) {
                stored_definition = Json::parse(schedule_states.front().at("definition").get<std::string>());
                const auto trigger = stored_definition.value("trigger", Json::object());
                after_completion = trigger.value("type", std::string{}) == "after_completion";
                retry_delay = trigger.value("delay_seconds", 1);
                if (retry_delay <= 0) retry_delay = 1;
                const auto configuration_rows = tables.query("SELECT settings FROM PROJECT_CONFIGURATION WHERE singleton = TRUE");
                if (!configuration_rows.empty()) {
                    const auto configuration = Json::parse(configuration_rows.front().at("settings").get<std::string>());
                    const auto scheduler = configuration.value("scheduler", Json::object());
                    scheduler_enabled = scheduler.value("enabled", false);
                    const auto project_rows = tables.query("SELECT workflow FROM PROJECT LIMIT 1");
                    const auto workflow = project_rows.empty() ? Json::object() :
                        Json::parse(project_rows.front().at("workflow").get<std::string>());
                    desired_definition = Json{{"id", schedule_id},
                        {"workflow_id", workflow.value("metadata", Json::object()).value("workflow_id", std::string{})},
                        {"execution_mode", scheduler.value("execution_mode", std::string{"detailed"})},
                        {"trigger", scheduler.value("trigger", Json::object())}};
                    if (scheduler.contains("retry_policy"))
                        desired_definition["retry_policy"] = scheduler.at("retry_policy");
                }
                if (outcome == "failed") {
                    const auto policy = stored_definition.value("retry_policy", Json::object());
                    const auto retries_used = std::stoi(schedule_states.front().value("retry_count", std::string{"0"}));
                    retry = scheduler_enabled && retries_used < policy.value("max_retries", 0);
                    retry_delay = policy.value("retry_delay_seconds", 30);
                }
            }
            tables.execute("UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = " + sql_quote(retry ? "due" : outcome) +
                ", active_launch_id = NULL, updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + sql_quote(schedule_id) +
                " AND generation = " + std::to_string(generation) + " AND occurrence_key = " + sql_quote(occurrence_key) +
                " AND active_launch_id = " + sql_quote(launch_id));
            const bool active_occurrence_matches = !schedule_states.empty() &&
                !schedule_states.front().at("active_occurrence_id").is_null() &&
                schedule_states.front().at("active_occurrence_id").get<std::string>() == occurrence_id;
            const bool settings_changed = stored_definition != desired_definition;
            if (active_occurrence_matches && settings_changed && !retry &&
                outcome != "cancelled" && outcome != "interrupted") {
                const auto next_generation = generation + 1;
                const auto next_trigger = desired_definition.value("trigger", Json::object());
                const auto next_trigger_type = next_trigger.value("type", std::string{});
                const auto next_delay = next_trigger.value("delay_seconds", 0);
                const bool suspend_after_failure = outcome == "failed" && next_trigger_type == "after_completion";
                const auto next_lifecycle = !scheduler_enabled ? "disabled" :
                    (suspend_after_failure ? "suspended" : "active");
                std::string next_due = "NULL";
                if (scheduler_enabled && outcome == "completed" && next_trigger_type == "after_completion")
                    next_due = "CURRENT_TIMESTAMP + " + std::to_string(next_delay) + " * INTERVAL '1 second'";
                tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET generation = " + std::to_string(next_generation) +
                    ", definition = " + sql_quote(desired_definition.dump()) + "::JSON, lifecycle = " +
                    sql_quote(next_lifecycle) + ", interval_anchor = NULL, next_due = " + next_due +
                    ", retry_count = 0, active_occurrence_id = NULL, last_diagnostic = " +
                    (outcome == "failed" ? sql_quote("Workflow execution did not complete successfully.") : "NULL") +
                    ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + sql_quote(schedule_id) +
                    " AND generation = " + std::to_string(generation) + " AND active_occurrence_id = " + sql_quote(occurrence_id));
                return;
            }
            tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET active_occurrence_id = NULL, "
                "next_due = CASE WHEN " + sql_quote(after_completion && outcome == "completed" ? "yes" : "no") +
                    " = 'yes' THEN CURRENT_TIMESTAMP + " + std::to_string(retry_delay) + " * INTERVAL '1 second' "
                    "WHEN " + sql_quote(retry ? "yes" : "no") + " = 'yes' THEN CURRENT_TIMESTAMP + " +
                    std::to_string(retry_delay) + " * INTERVAL '1 second' ELSE next_due END, "
                "retry_count = CASE WHEN " + sql_quote(outcome == "completed" || (outcome == "failed" && !retry) ? "reset" : "keep") +
                    " = 'reset' THEN 0 WHEN " + sql_quote(retry ? "increment" : "keep") +
                    " = 'increment' THEN retry_count + 1 ELSE retry_count END, "
                "lifecycle = CASE WHEN " + sql_quote(outcome) + " IN ('cancelled', 'interrupted') OR " +
                    sql_quote(after_completion && outcome == "failed" && !retry ? "yes" : "no") +
                    " = 'yes' THEN " + sql_quote(scheduler_enabled ? "suspended" : "disabled") + " ELSE lifecycle END, "
                "last_diagnostic = CASE WHEN " + sql_quote(outcome) + " IN ('failed', 'interrupted') THEN 'Workflow execution did not complete successfully.' "
                "WHEN " + sql_quote(outcome) + " = 'cancelled' THEN 'Workflow run was cancelled.' ELSE NULL END, "
                "updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + sql_quote(schedule_id) + " AND generation = " +
                std::to_string(generation) + " AND active_occurrence_id = " + sql_quote(occurrence_id));
        }
    }

    WorkflowExecutionManager::WorkflowExecutionManager(Project &project) noexcept : project_(&project) {}

    Json WorkflowExecutionManager::create(const Json &request)
    {
        const auto workflow = project_->get_workflow().to_json();
        const auto workflow_metadata = workflow.value("metadata", Json::object());
        const auto revision = request.value("workflow_revision", workflow_metadata.value("version", 0));
        const auto definition_revision = request.value("definition_revision",
            workflow_metadata.value("definition_revision", revision));
        const auto workflow_id = request.value("workflow_id", workflow_metadata.value("workflow_id", std::string{}));
        auto progress = request.value("progress", Json::object());
        if (!progress.is_object()) progress = Json::object();
        const auto requested_launch_id = request.value("launch_id", std::string{});
        const auto launch_id = requested_launch_id.empty() ? generated_project_store_id() : requested_launch_id;
        progress["launch_id"] = launch_id;
        const auto trigger_kind = request.value("trigger_kind", std::string{"manual"});
        const auto execution_mode = request.value("execution_mode", std::string{"detailed"});
        const bool scheduled = request.contains("schedule_id");
        const auto schedule_id = scheduled ? request.at("schedule_id").get<std::string>() : std::string{};
        const auto generation = scheduled ? request.at("schedule_generation").get<std::int64_t>() : 0;
        const auto occurrence_key = scheduled ? request.at("occurrence_key").get<std::string>() : std::string{};
        const auto attempt = request.value("attempt", 1);
        if (launch_id.empty() || workflow_id.empty() || trigger_kind.empty() ||
            (execution_mode != "detailed" && execution_mode != "pipeline") || attempt < 1)
            throw Error(ErrorCode::InvalidArgument, "workflow admission metadata is invalid");
        if (scheduled && (schedule_id.empty() || generation < 1 || occurrence_key.empty() || attempt < 1))
            throw Error(ErrorCode::InvalidArgument, "scheduled admission requires schedule_id, positive schedule_generation, occurrence_key, and positive attempt");

        bool already_accepted = false;
        std::string accepted_launch_id = launch_id;
        Json prior_admission;
        ProjectTableStore::transaction(*project_,
            {"WORKFLOW_EXECUTION", "PROJECT_RUN_HISTORY", "PROJECT_SCHEDULE_OCCURRENCE", "PROJECT_SCHEDULE_STATE"},
            [&](ProjectTableStore &tables) {
                if (scheduled) {
                    const auto existing = tables.query("SELECT * FROM PROJECT_RUN_HISTORY WHERE schedule_id = " +
                        detail::sql_quote(schedule_id) + " AND generation = " + std::to_string(generation) +
                        " AND occurrence_key = " + detail::sql_quote(occurrence_key) + " AND attempt = " + std::to_string(attempt) + " LIMIT 1");
                    if (!existing.empty()) {
                        already_accepted = true;
                        accepted_launch_id = existing.front().at("launch_id").get<std::string>();
                        prior_admission = existing.front();
                        return;
                    }
                }
                const auto existing_execution = tables.query("SELECT status FROM WORKFLOW_EXECUTION LIMIT 1");
                if (!existing_execution.empty()) {
                    const auto status = existing_execution.front().value("status", std::string{});
                    if (status == "queued" || status == "running" || status == "cancelling")
                        throw Error(ErrorCode::InvalidArgument,
                                    "an active workflow execution already owns this project");
                }
                if (scheduled) {
                    const auto states = tables.query("SELECT generation, lifecycle, active_occurrence_id FROM PROJECT_SCHEDULE_STATE WHERE schedule_id = " + detail::sql_quote(schedule_id));
                    if (states.size() != 1 || std::stoll(states.front().at("generation").get<std::string>()) != generation ||
                        states.front().value("lifecycle", std::string{}) != "active")
                        throw Error(ErrorCode::InvalidArgument, "scheduled launch uses a disabled or stale schedule generation");
                    const auto occurrences = tables.query("SELECT status, attempt, active_launch_id FROM PROJECT_SCHEDULE_OCCURRENCE WHERE schedule_id = " +
                        detail::sql_quote(schedule_id) + " AND generation = " + std::to_string(generation) +
                        " AND occurrence_key = " + detail::sql_quote(occurrence_key));
                    if (occurrences.size() != 1 ||
                        (occurrences.front().value("status", std::string{}) != "pending" &&
                         occurrences.front().value("status", std::string{}) != "due"))
                        throw Error(ErrorCode::InvalidArgument, "schedule occurrence is missing or is no longer claimable");
                    tables.execute("UPDATE PROJECT_SCHEDULE_OCCURRENCE SET status = 'claimed', attempt = " +
                        std::to_string(attempt) + ", active_launch_id = " + detail::sql_quote(launch_id) +
                        ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " + detail::sql_quote(schedule_id) +
                        " AND generation = " + std::to_string(generation) + " AND occurrence_key = " +
                        detail::sql_quote(occurrence_key) + " AND status IN ('pending', 'due')");
                    const auto state_occurrence = schedule_id + ":" + std::to_string(generation) + ":" + occurrence_key;
                    tables.execute("UPDATE PROJECT_SCHEDULE_STATE SET active_occurrence_id = " +
                        detail::sql_quote(state_occurrence) + ", updated_at = CURRENT_TIMESTAMP WHERE schedule_id = " +
                        detail::sql_quote(schedule_id) + " AND generation = " + std::to_string(generation));
                }
                tables.execute("DELETE FROM WORKFLOW_EXECUTION");
                tables.execute("INSERT INTO WORKFLOW_EXECUTION (workflow_revision, launch_snapshot, status, progress, started_at) VALUES (" +
                    std::to_string(revision) + ", " + detail::sql_quote(workflow.dump()) + "::JSON, 'queued', " +
                    detail::sql_quote(progress.dump()) + "::JSON, CURRENT_TIMESTAMP)");
                const auto nullable = [](const std::string &value) {
                    return value.empty() ? std::string("NULL") : detail::sql_quote(value);
                };
                tables.execute("INSERT INTO PROJECT_RUN_HISTORY (launch_id, schedule_id, generation, occurrence_key, attempt, workflow_id, workflow_revision, trigger_kind, execution_mode, started_at, outcome) VALUES (" +
                    detail::sql_quote(launch_id) + ", " + nullable(schedule_id) + ", " +
                    (scheduled ? std::to_string(generation) : "NULL") + ", " + nullable(occurrence_key) + ", " +
                    std::to_string(attempt) + ", " + detail::sql_quote(workflow_id) + ", " +
                    std::to_string(definition_revision) + ", " + detail::sql_quote(trigger_kind) + ", " +
                    detail::sql_quote(execution_mode) + ", CURRENT_TIMESTAMP, 'queued')");
            });
        auto execution = already_accepted ? prior_admission : current();
        execution["already_accepted"] = already_accepted;
        execution["launch_id"] = accepted_launch_id;
        if (already_accepted) execution["status"] = execution.value("outcome", std::string{"queued"});
        return execution;
    }

    Json WorkflowExecutionManager::current() const
    {
        auto rows = project_->query_json("SELECT workflow_revision, status, progress, result_reference, error FROM WORKFLOW_EXECUTION LIMIT 1");
        if (rows.empty())
            throw Error(ErrorCode::InvalidArgument, "workflow execution not found");
        auto execution = rows.at(0);
        auto progress = execution.value("progress", Json::object());
        if (progress.is_string()) progress = Json::parse(progress.get<std::string>());
        execution["progress"] = progress;
        execution["launch_id"] = progress.is_object()
            ? progress.value("launch_id", std::string{}) : std::string{};
        return execution;
    }

    Json WorkflowExecutionManager::list() const
    {
        auto rows = project_->query_json("SELECT workflow_revision, status, progress, result_reference, error FROM WORKFLOW_EXECUTION");
        for (auto &execution : rows) {
            auto progress = execution.value("progress", Json::object());
            if (progress.is_string()) progress = Json::parse(progress.get<std::string>());
            execution["progress"] = progress;
            execution["launch_id"] = progress.is_object()
                ? progress.value("launch_id", std::string{}) : std::string{};
        }
        return rows;
    }

    Json WorkflowExecutionManager::transition(ExecutionState state)
    {
        const auto target = detail::execution_state_name(state);
        ProjectTableStore::transaction(*project_,
            {"PROJECT", "WORKFLOW_EXECUTION", "PROJECT_RUN_HISTORY", "PROJECT_SCHEDULE_OCCURRENCE", "PROJECT_SCHEDULE_STATE", "PROJECT_CONFIGURATION"},
            [&](ProjectTableStore &tables) {
                const auto rows = tables.query("SELECT status, progress FROM WORKFLOW_EXECUTION LIMIT 1");
                if (rows.empty()) throw Error(ErrorCode::InvalidArgument, "workflow execution not found");
                const auto current_state = detail::execution_state(rows.front().value("status", std::string{}));
                if (!valid_execution_transition(current_state, state))
                    throw Error(ErrorCode::InvalidArgument, "invalid execution transition");
                const auto progress = Json::parse(rows.front().at("progress").get<std::string>());
                const auto launch_id = progress.value("launch_id", std::string{});
                tables.execute("UPDATE WORKFLOW_EXECUTION SET status = " + detail::sql_quote(target) +
                    ", completed_at = CASE WHEN " + detail::sql_quote(target) +
                    " IN ('completed', 'failed', 'cancelled', 'interrupted') THEN CURRENT_TIMESTAMP ELSE completed_at END, updated_at = CURRENT_TIMESTAMP");
                if (state == ExecutionState::completed || state == ExecutionState::failed ||
                    state == ExecutionState::cancelled || state == ExecutionState::interrupted)
                    detail::update_run_history_for_terminal(tables, launch_id, target);
            });
        return current();
    }

    Json WorkflowExecutionManager::cancel()
    {
        const auto rows = project_->query_json("SELECT status FROM WORKFLOW_EXECUTION LIMIT 1");
        if (rows.empty())
            throw Error(ErrorCode::InvalidArgument, "workflow execution not found");
        const auto current_state = detail::execution_state(rows.at(0).at("status").get<std::string>());
        if (current_state == ExecutionState::queued)
            return transition(ExecutionState::cancelled);
        if (current_state == ExecutionState::running)
            return transition(ExecutionState::cancelling);
        throw Error(ErrorCode::InvalidArgument, "execution cannot be cancelled");
    }

    Json WorkflowExecutionManager::scheduler_tick(const std::string &worker_id)
    {
        if (worker_id.empty())
            throw Error(ErrorCode::InvalidArgument, "worker_id must not be empty");
        ProjectTableStore::transaction(*project_, {"WORKFLOW_EXECUTION", "PROJECT_RUN_HISTORY"},
            [&](ProjectTableStore &tables) {
                tables.execute("UPDATE WORKFLOW_EXECUTION SET status = 'running', process_id = " +
                    detail::sql_quote(worker_id) + ", server_id = " + detail::sql_quote(worker_id) +
                    ", started_at = CURRENT_TIMESTAMP, updated_at = CURRENT_TIMESTAMP WHERE status = 'queued' AND (process_id IS NULL OR process_id = '')");
                const auto rows = tables.query("SELECT status, process_id, progress FROM WORKFLOW_EXECUTION LIMIT 1");
                if (rows.empty() || rows.front().value("status", std::string{}) != "running" ||
                    rows.front().value("process_id", std::string{}) != worker_id)
                    throw Error(ErrorCode::InvalidArgument, "stale or conflicting workflow worker claim");
                const auto launch_id = Json::parse(rows.front().at("progress").get<std::string>()).value("launch_id", std::string{});
                if (!launch_id.empty())
                    tables.execute("UPDATE PROJECT_RUN_HISTORY SET outcome = 'running' WHERE launch_id = " +
                        detail::sql_quote(launch_id) + " AND outcome = 'queued'");
            });
        return current();
    }

    Json WorkflowExecutionManager::release_worker(const std::string &worker_id, ExecutionState state)
    {
        if (worker_id.empty() || (state != ExecutionState::completed && state != ExecutionState::failed && state != ExecutionState::cancelled && state != ExecutionState::interrupted))
        {
            throw Error(ErrorCode::InvalidArgument, "invalid workflow worker release");
        }
        const auto target = detail::execution_state_name(state);
        ProjectTableStore::transaction(*project_,
            {"PROJECT", "WORKFLOW_EXECUTION", "PROJECT_RUN_HISTORY", "PROJECT_SCHEDULE_OCCURRENCE", "PROJECT_SCHEDULE_STATE", "PROJECT_CONFIGURATION"},
            [&](ProjectTableStore &tables) {
                tables.execute("UPDATE WORKFLOW_EXECUTION SET status = " + detail::sql_quote(target) +
                    ", completed_at = CURRENT_TIMESTAMP, updated_at = CURRENT_TIMESTAMP WHERE process_id = " +
                    detail::sql_quote(worker_id) + " AND status IN ('running', 'cancelling')");
                const auto rows = tables.query("SELECT status, process_id, progress FROM WORKFLOW_EXECUTION LIMIT 1");
                if (rows.empty() || rows.front().value("status", std::string{}) != target ||
                    rows.front().value("process_id", std::string{}) != worker_id)
                    throw Error(ErrorCode::InvalidArgument, "stale workflow worker cannot release execution");
                const auto launch_id = Json::parse(rows.front().at("progress").get<std::string>()).value("launch_id", std::string{});
                detail::update_run_history_for_terminal(tables, launch_id, target);
            });
        return current();
    }

    std::size_t WorkflowExecutionManager::recover_interrupted()
    {
        const auto rows = list();
        std::size_t running = 0;
        for (const auto &row : rows)
            if (row.value("status", "") == "running")
                ++running;
        project_->execute_sql("UPDATE WORKFLOW_EXECUTION SET status = 'interrupted', completed_at = CURRENT_TIMESTAMP, updated_at = CURRENT_TIMESTAMP WHERE status = 'running'");
        return running;
    }

} // namespace streamfind
