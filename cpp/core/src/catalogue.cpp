/**
 * @file catalogue.cpp
 * @brief Read-only catalogue.duckdb reader (see streamfind/catalogue.hpp).
 */

#include "streamfind/catalogue.hpp"

#include <cstdlib>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <set>
#include <string>
#include <stdexcept>

#include <duckdb.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef STREAMFIND_INSTALL_PREFIX
#define STREAMFIND_INSTALL_PREFIX ""
#endif

namespace streamfind::catalogue {
namespace detail {

Json mcp_output_schema(Json schema) {
    if (schema.is_object()) {
        if (schema.value("type", std::string{}) == "json") schema["type"] = "object";
        for (auto &[key, value] : schema.items()) {
            (void)key;
            value = mcp_output_schema(std::move(value));
        }
    } else if (schema.is_array()) {
        for (auto &value : schema) value = mcp_output_schema(std::move(value));
    }
    return schema;
}

std::optional<std::string> runtime_path;
std::optional<Json> runtime_document;
void validate_catalogue_document(const Json &document, const char *name) {
    if (!document.is_object() || !document.contains("version") ||
        !document.at("version").is_number_integer() || document.at("version") != 3 ||
        !document.contains("entries") || !document.at("entries").is_array() ||
        !document.contains("project_database_tables") ||
        !document.at("project_database_tables").is_array())
        throw std::invalid_argument(std::string("catalogue: incompatible ") + name +
                                    " catalogue schema");
}

std::optional<std::string> env_path() {
    const char *value = std::getenv("STREAMFIND_CATALOGUE");
    if (!value || !*value) return std::nullopt;
    return std::string(value);
}

std::filesystem::path executable_dir() {
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

std::optional<std::string> binary_relative() {
    const auto candidate = executable_dir() / "catalogue.duckdb";
    if (std::filesystem::exists(candidate)) return candidate.string();
    return std::nullopt;
}

/// Release/install layout: <prefix>/bin/<exe> + <prefix>/core/.
/// Resolving relative to the executable makes unpacked release archives
/// relocatable (no compile-time prefix dependency).
std::optional<std::string> binary_relative_share() {
    const auto candidate = executable_dir().parent_path() / "core" / "catalogue.duckdb";
    if (std::filesystem::exists(candidate)) return candidate.string();
    const auto core_candidate = executable_dir().parent_path() / "core" / "core-catalogue.duckdb";
    if (std::filesystem::exists(core_candidate)) return core_candidate.string();
    return std::nullopt;
}

std::optional<std::string> install_data_dir() {
    const std::string prefix = STREAMFIND_INSTALL_PREFIX;
    if (prefix.empty()) return std::nullopt;
    const auto candidate = std::filesystem::path(prefix) / "share" / "streamfind" / "catalogue.duckdb";
    if (std::filesystem::exists(candidate)) return candidate.string();
    return std::nullopt;
}

class CatalogueReader {
public:
    explicit CatalogueReader(const std::string &path) {
        duckdb_config config = nullptr;
        char *error = nullptr;
        if (duckdb_create_config(&config) == DuckDBError) {
            throw Error(ErrorCode::DatabaseError, "catalogue: failed to create DuckDB config");
        }
        duckdb_set_config(config, "access_mode", "READ_ONLY");
        const duckdb_state state = duckdb_open_ext(path.c_str(), &database_, config, &error);
        duckdb_destroy_config(&config);
        if (state == DuckDBError) {
            std::string message = error ? error : "failed to open catalogue.duckdb";
            if (error) duckdb_free(error);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        if (duckdb_connect(database_, &connection_) == DuckDBError) {
            duckdb_close(&database_);
            throw Error(ErrorCode::DatabaseError, "catalogue: failed to connect");
        }
    }

    ~CatalogueReader() {
        if (connection_) duckdb_disconnect(&connection_);
        if (database_) duckdb_close(&database_);
    }

    CatalogueReader(const CatalogueReader &) = delete;
    CatalogueReader &operator=(const CatalogueReader &) = delete;

    Json entries() const {
        duckdb_result result{};
        const char *sql =
            "SELECT canonical_id, kind, plugin, label, definition, category, invocation_model, "
            "requires_connection, guidance, next_operations, interface_guidance, executable, "
            "exposed, mcp_name, input_schema, parameters, result_schema, reads_tables, "
            "writes_tables, single_occurrence, mutates_project, module_id, conditional_reads, result_id, project_entry, input_ports, output_ports, cli_syntax, plugin_label, module_label, asset_id, operation_version, cacheable, execution_effect, retry_safety, operation_role, operation_class, inherit_input_context, variable_action, plugin_short_label, module_short_label "
            "FROM catalogue_entries ORDER BY canonical_id";
        if (duckdb_query(connection_, sql, &result) == DuckDBError) {
            std::string message = duckdb_result_error(&result) ? duckdb_result_error(&result) : "query failed";
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json entries = Json::array();
        const idx_t rows = duckdb_row_count(&result);
        for (idx_t row = 0; row < rows; ++row) {
            entries.push_back(read_entry(result, row));
        }
        duckdb_destroy_result(&result);
        return entries;
    }

    Json tables(const std::string &plugin, const std::string &module_id) const {
        duckdb_result result{};
        const std::string sql = "SELECT table_contract_name, module_id, resource_id, CAST(columns AS VARCHAR), CAST(navigation_columns AS VARCHAR), asset_id, label, description FROM catalogue_tables WHERE plugin = '" +
                                plugin + "' AND module_id = '" + module_id + "' ORDER BY table_contract_name";
        if (duckdb_query(connection_, sql.c_str(), &result) == DuckDBError) {
            const std::string message = duckdb_result_error(&result) ? duckdb_result_error(&result) : "query failed";
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json output = Json::array();
        for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
            output.push_back(Json{{"table_contract_name", text(result, 0, row)},
                                  {"module_id", text(result, 1, row)},
                                  {"resource_id", text(result, 2, row)},
                                  {"columns", value(result, 3, row)},
                                  {"navigation_columns", value(result, 4, row)},
                                  {"asset_id", text(result, 5, row)},
                                  {"label", text(result, 6, row)},
                                  {"description", text(result, 7, row)}});
        duckdb_destroy_result(&result);
        return output;
    }

    Json project_database_tables(const std::string &plugin, const std::string &module_id) const {
        duckdb_result result{};
        const std::string sql = "SELECT resource_id, plugin, module_id, engine, table_name, CAST(columns AS VARCHAR), asset_id "
                                "FROM catalogue_project_database_tables WHERE plugin = '" + plugin +
                                "' AND (module_id = '" + module_id + "' OR '" + module_id +
                                "' = '') ORDER BY table_name";
        if (duckdb_query(connection_, sql.c_str(), &result) == DuckDBError) {
            const std::string message = duckdb_result_error(&result) ? duckdb_result_error(&result) : "query failed";
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json output = Json::array();
        for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
            output.push_back(Json{{"resource_id", text(result, 0, row)}, {"plugin", text(result, 1, row)},
                                  {"module_id", text(result, 2, row)}, {"engine", text(result, 3, row)},
                                  {"name", text(result, 4, row)}, {"columns", value(result, 5, row)},
                                  {"asset_id", text(result, 6, row)}});
        duckdb_destroy_result(&result);
        return output;
    }

    Json document() const {
        duckdb_result result{};
        const char *sql = "SELECT table_contract_name, plugin, module_id, resource_id, CAST(columns AS VARCHAR), CAST(navigation_columns AS VARCHAR), asset_id, label, description FROM catalogue_tables ORDER BY table_contract_name";
        if (duckdb_query(connection_, sql, &result) == DuckDBError) {
            const std::string message = duckdb_result_error(&result) ? duckdb_result_error(&result) : "query failed";
            duckdb_destroy_result(&result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json table_list = Json::array();
        for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
            table_list.push_back(Json{{"table_contract_name", text(result, 0, row)}, {"plugin", text(result, 1, row)},
                                      {"module_id", text(result, 2, row)}, {"resource_id", text(result, 3, row)},
                                      {"columns", value(result, 4, row)}, {"navigation_columns", value(result, 5, row)},
                                      {"asset_id", text(result, 6, row)},
                                      {"label", text(result, 7, row)},
                                      {"description", text(result, 8, row)}});
        duckdb_destroy_result(&result);
        duckdb_result project_tables_result{};
        const char *project_tables_sql = "SELECT resource_id, plugin, module_id, engine, table_name, CAST(columns AS VARCHAR), asset_id FROM catalogue_project_database_tables ORDER BY table_name";
        if (duckdb_query(connection_, project_tables_sql, &project_tables_result) == DuckDBError) {
            const std::string message = duckdb_result_error(&project_tables_result) ? duckdb_result_error(&project_tables_result) : "query failed";
            duckdb_destroy_result(&project_tables_result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json project_database_tables = Json::array();
        for (idx_t row = 0; row < duckdb_row_count(&project_tables_result); ++row)
            project_database_tables.push_back(Json{{"resource_id", text(project_tables_result, 0, row)},
                                                   {"plugin", text(project_tables_result, 1, row)},
                                                   {"module_id", text(project_tables_result, 2, row)},
                                                   {"engine", text(project_tables_result, 3, row)},
                                                   {"name", text(project_tables_result, 4, row)},
                                                   {"columns", value(project_tables_result, 5, row)},
                                                   {"asset_id", text(project_tables_result, 6, row)}});
        duckdb_destroy_result(&project_tables_result);
        duckdb_result terms_result{};
        if (duckdb_query(connection_, "SELECT CAST(term AS VARCHAR) FROM catalogue_ontology_terms ORDER BY resource_id", &terms_result) == DuckDBError) {
            const std::string message = duckdb_result_error(&terms_result) ? duckdb_result_error(&terms_result) : "query failed";
            duckdb_destroy_result(&terms_result);
            throw Error(ErrorCode::DatabaseError, "catalogue: " + message);
        }
        Json ontology_terms = Json::array();
        for (idx_t row = 0; row < duckdb_row_count(&terms_result); ++row)
            ontology_terms.push_back(value(terms_result, 0, row));
        duckdb_destroy_result(&terms_result);
        Json metadata = Json::object();
        duckdb_result metadata_result{};
        if (duckdb_query(connection_, "SELECT key, value FROM catalogue_metadata", &metadata_result) == DuckDBSuccess) {
            for (idx_t row = 0; row < duckdb_row_count(&metadata_result); ++row)
                metadata[text(metadata_result, 0, row)] = text(metadata_result, 1, row);
        }
        duckdb_destroy_result(&metadata_result);
        return Json{{"version", 3}, {"entries", entries()}, {"tables", std::move(table_list)},
                    {"project_database_tables", std::move(project_database_tables)}, {"ontology_terms", std::move(ontology_terms)},
                    {"metadata", std::move(metadata)}};
    }

private:
    static bool is_null(duckdb_result &result, idx_t column, idx_t row) {
        return duckdb_value_is_null(&result, column, row) != 0;
    }

    static std::string text(duckdb_result &result, idx_t column, idx_t row) {
        char *value = duckdb_value_varchar(&result, column, row);
        if (!value) return {};
        std::string output(value);
        duckdb_free(value);
        return output;
    }

    static Json value(duckdb_result &result, idx_t column, idx_t row) {
        if (is_null(result, column, row)) return Json(nullptr);
        const std::string raw = text(result, column, row);
        if (raw.empty()) return Json(nullptr);
        try {
            return Json::parse(raw);
        } catch (const std::exception &error) {
            throw Error(ErrorCode::SchemaMismatch,
                        std::string("catalogue: invalid JSON value: ") + error.what());
        }
    }

    static Json boolean(duckdb_result &result, idx_t column, idx_t row) {
        if (is_null(result, column, row)) return Json(nullptr);
        return duckdb_value_boolean(&result, column, row) != 0;
    }

    Json read_entry(duckdb_result &result, idx_t row) const {
        const std::string kind = text(result, 1, row);
        Json entry = {
            {"kind", kind},
            {"canonical_id", text(result, 0, row)},
            {"asset_id", text(result, 30, row)},
            {"plugin", text(result, 2, row)},
            {"label", text(result, 3, row)},
            {"definition", text(result, 4, row)},
            {"interface", Json{
                {"category", text(result, 5, row)},
                {"invocation_model", text(result, 6, row)},
                {"requires_connection", boolean(result, 7, row)},
                {"guidance", text(result, 8, row)},
                {"next_operations", value(result, 9, row)},
            }},
            {"interface_guidance", text(result, 10, row)},
            {"executable", boolean(result, 11, row)},
            {"exposed", boolean(result, 12, row)},
        };
        const auto input_schema = value(result, 14, row);
        const auto parameters = value(result, 15, row);
        if (!is_null(result, 13, row)) {
            entry["mcp"] = Json{{"name", text(result, 13, row)}, {"input_schema", input_schema}};
        }
        entry["parameters"] = value(result, 15, row);
        entry["result"] = Json{{"schema", value(result, 16, row)}};
        entry["result"]["asset_id"] = entry["result"]["schema"].value("x-streamfind-asset-id", std::string{});
        entry["effects"] = Json{
            {"mutates_project", boolean(result, 20, row)},
            {"reads", value(result, 17, row)},
            {"writes", value(result, 18, row)},
            {"conditional_reads", value(result, 22, row)},
        };
        if (kind == "method") {
            entry["single_occurrence"] = boolean(result, 19, row);
        }
        entry["module_id"] = text(result, 21, row);
        entry["result"]["id"] = text(result, 23, row);
        entry["project_entry"] = boolean(result, 24, row);
        entry["input_ports"] = value(result, 25, row);
        entry["output_ports"] = value(result, 26, row);
        entry["operation_version"] = text(result, 31, row);
        entry["cacheable"] = boolean(result, 32, row);
        entry["execution_effect"] = text(result, 33, row);
        entry["retry_safety"] = text(result, 34, row);
        entry["operation_role"] = text(result, 35, row);
        entry["operation_class"] = text(result, 36, row);
        entry["inherit_input_context"] = boolean(result, 37, row);
        entry["variable_action"] = text(result, 38, row);
        const auto cli_syntax = text(result, 27, row);
        if (!cli_syntax.empty()) entry["interface"]["cli_syntax"] = cli_syntax;
        entry["plugin_label"] = text(result, 28, row);
        entry["module_label"] = text(result, 29, row);
        entry["plugin_short_label"] = text(result, 39, row);
        entry["module_short_label"] = text(result, 40, row);
        return entry;
    }

    duckdb_database database_{nullptr};
    duckdb_connection connection_{nullptr};
};

}  // namespace detail

Json import_plugin_catalogue(const Json &base,
                             const Json &plugin,
                             std::string_view expected_plugin,
                             const std::vector<std::string> &expected_modules,
                             std::string_view expected_namespace) {
    detail::validate_catalogue_document(base, "base");
    detail::validate_catalogue_document(plugin, "plugin");
    if (expected_plugin.empty() || expected_modules.empty() || expected_namespace.empty())
        throw std::invalid_argument("catalogue: plugin ownership contract is empty");
    if (!plugin.contains("metadata") || !plugin.at("metadata").is_object() ||
        plugin.at("metadata").value("plugin_id", "") != expected_plugin ||
        plugin.at("metadata").value("ontology_namespace", "") != expected_namespace ||
        plugin.at("metadata").value("named_graph", "") != expected_namespace)
        throw std::invalid_argument("catalogue: plugin provenance does not match its manifest owner");

    const std::set<std::string> modules(expected_modules.begin(), expected_modules.end());
    std::set<std::string> ids;
    for (const auto &entry : base.at("entries")) {
        if (!entry.is_object() || !entry.contains("canonical_id") ||
            !entry.at("canonical_id").is_string())
            throw std::invalid_argument("catalogue: base entry has no canonical_id");
        const auto id = entry.at("canonical_id").get<std::string>();
        if (!ids.insert(id).second)
            throw std::invalid_argument("catalogue: duplicate canonical ID " + id);
    }

    Json merged = base;
    if (!merged.contains("ontology_terms")) merged["ontology_terms"] = Json::array();
    std::set<std::string> term_ids;
    for (const auto &term : merged.at("ontology_terms"))
        term_ids.insert(term.at("resource_id").get<std::string>());
    if (plugin.contains("ontology_terms")) {
        for (const auto &term : plugin.at("ontology_terms")) {
            const auto id = term.value("resource_id", "");
            if (id.empty() || !id.starts_with(expected_namespace) || !term_ids.insert(id).second)
                throw std::invalid_argument("catalogue: invalid or duplicate ontology term " + id);
            merged["ontology_terms"].push_back(term);
        }
    }
    if (!merged.contains("tables") || !merged.at("tables").is_array())
        merged["tables"] = Json::array();
    if (!merged.contains("project_database_tables") || !merged.at("project_database_tables").is_array())
        throw std::invalid_argument("catalogue: project database table collection is missing");
    std::set<std::string> table_contract_names;
    for (const auto &table : merged.at("tables")) {
        if (!table.is_object()) throw std::invalid_argument("catalogue: base table is not an object");
        table_contract_names.insert(table.value("resource_id", ""));
    }
    for (const auto &entry : plugin.at("entries")) {
        if (!entry.is_object() || !entry.contains("canonical_id") ||
            !entry.at("canonical_id").is_string() ||
            !entry.contains("plugin") || !entry.at("plugin").is_string() ||
            !entry.contains("module_id") || !entry.at("module_id").is_string())
            throw std::invalid_argument("catalogue: plugin entry is missing ownership metadata");
        const auto id = entry.at("canonical_id").get<std::string>();
        if (entry.at("plugin").get<std::string>() != expected_plugin)
            throw std::invalid_argument("catalogue: plugin entry has wrong plugin " + id);
        if (!modules.contains(entry.at("module_id").get<std::string>()))
            throw std::invalid_argument("catalogue: plugin entry has wrong module " + id);
        if (!ids.insert(id).second)
            throw std::invalid_argument("catalogue: duplicate canonical ID " + id);
        merged["entries"].push_back(entry);
    }
    if (plugin.contains("tables") && plugin.at("tables").is_array()) {
        for (const auto &table : plugin.at("tables")) {
            if (!table.is_object()) throw std::invalid_argument("catalogue: plugin table is not an object");
            if (table.value("plugin", "") != expected_plugin ||
                !modules.contains(table.value("module_id", "")))
                throw std::invalid_argument("catalogue: plugin table has wrong ownership");
            const auto resource_id = table.value("resource_id", "");
            if (resource_id.empty() || !table_contract_names.insert(resource_id).second)
                throw std::invalid_argument("catalogue: duplicate table resource " + resource_id);
            merged["tables"].push_back(table);
        }
    }
    std::set<std::string> project_database_table_ids;
    for (const auto &table : merged.at("project_database_tables"))
        project_database_table_ids.insert(table.value("resource_id", ""));
    if (plugin.contains("project_database_tables") && plugin.at("project_database_tables").is_array()) {
        for (const auto &table : plugin.at("project_database_tables")) {
            if (!table.is_object() || table.value("plugin", "") != expected_plugin ||
                !modules.contains(table.value("module_id", "")))
                throw std::invalid_argument("catalogue: plugin project database table has wrong ownership");
            const auto id = table.value("resource_id", "");
            if (id.empty() || !project_database_table_ids.insert(id).second)
                throw std::invalid_argument("catalogue: duplicate project database table " + id);
            merged["project_database_tables"].push_back(table);
        }
    }
    return merged;
}

std::optional<std::string> find_path() {
    if (detail::runtime_path) return detail::runtime_path;
    if (auto path = detail::env_path()) return path;
    if (auto path = detail::binary_relative()) return path;
    if (auto path = detail::binary_relative_share()) return path;
    if (auto path = detail::install_data_dir()) return path;
    return std::nullopt;
}

std::optional<std::string> find_core_path() {
    if (const char *value = std::getenv("STREAMFIND_CORE_CATALOGUE"); value && *value)
        return std::string(value);
    const auto executable = detail::executable_dir();
    const std::vector<std::filesystem::path> candidates = {
        executable.parent_path() / "core" / "core-catalogue.duckdb",
        executable / "semantic_catalogue" / "core" / "catalogue.duckdb",
        executable.parent_path() / "semantic_catalogue" / "core" / "catalogue.duckdb",
        executable.parent_path() / "share" / "streamfind" / "core" / "catalogue.duckdb",
        executable.parent_path() / "share" / "streamfind" / "catalogue.duckdb"};
    for (const auto &candidate : candidates)
        if (std::filesystem::exists(candidate)) return candidate.string();
    return std::nullopt;
}

void set_runtime_path(const std::string &path) { detail::runtime_path = path; }

void set_runtime_document(Json document) {
    detail::validate_catalogue_document(document, "runtime");
    detail::runtime_document = std::move(document);
}

std::optional<Json> load_document(const std::string &path) {
    try {
        return detail::CatalogueReader(path).document();
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

namespace {

struct Catalogue {
    std::optional<Json> entries;
    std::string error;
    bool initialized{false};
};

/** @brief Whole-process catalogue, loaded once via the default search chain. */
const Catalogue &catalogue() {
    static Catalogue value;
    if (detail::runtime_document) {
        value.entries = detail::runtime_document->at("entries");
        value.error.clear();
        value.initialized = true;
        return value;
    }
    if (value.initialized) return value;
    value = [] {
        Catalogue result;
        if (detail::runtime_document) {
            result.entries = detail::runtime_document->at("entries");
            return result;
        }
        const auto path = find_path();
        if (!path) {
            result.error =
                "catalogue.duckdb not found; searched STREAMFIND_CATALOGUE, the executable directory, "
                "and the install data directory (core). Ensure the runtime knowledge base "
                "is installed alongside the binaries.";
            return result;
        }
        try {
            result.entries = detail::CatalogueReader(*path).entries();
        } catch (const std::exception &exception) {
            result.error = exception.what();
        }
        result.initialized = true;
        return result;
    }();
    return value;
}

}  // namespace

std::optional<Json> load(const std::optional<std::string> &path) {
    if (path) {
        try {
            return detail::CatalogueReader(*path).entries();
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }
    return catalogue().entries;
}

std::optional<std::pair<std::string, std::string>> operation_owner(std::string_view id) {
    const auto &entries = catalogue().entries;
    if (!entries) return std::nullopt;
    for (const auto &entry : *entries) {
        if (entry.value("kind", "") == "operation" && entry.value("canonical_id", "") == id)
            return std::pair{entry.value("plugin", ""), entry.value("module_id", "")};
    }
    return std::nullopt;
}

std::optional<Json> table_manifest_json(const std::string &plugin, const std::string &module_id) {
    if (detail::runtime_document) {
        Json output = Json::array();
        if (detail::runtime_document->contains("tables"))
            for (const auto &table : detail::runtime_document->at("tables"))
                if (table.value("plugin", "") == plugin &&
                    (module_id.empty() || table.value("module_id", "") == module_id))
                    output.push_back(table);
        return output;
    }
    const auto path = find_path();
    if (!path) return std::nullopt;
    try {
        return detail::CatalogueReader(*path).tables(plugin, module_id);
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

std::optional<Json> project_database_table_manifest_json(const std::string &plugin,
                                                          const std::string &module_id) {
    if (detail::runtime_document) {
        Json output = Json::array();
        if (detail::runtime_document->contains("project_database_tables"))
            for (const auto &table : detail::runtime_document->at("project_database_tables"))
                if (table.value("plugin", "") == plugin &&
                    (module_id.empty() || table.value("module_id", "") == module_id))
                    output.push_back(table);
        return output;
    }
    const auto path = find_path();
    if (!path) return std::nullopt;
    try {
        return detail::CatalogueReader(*path).project_database_tables(plugin, module_id);
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

std::optional<Json> tools_json() {
    const auto &entries = catalogue().entries;
    if (!entries) return std::nullopt;
    Json tools = Json::array();
    for (const auto &entry : *entries) {
        // Keep MCP discovery stable as plugins change. Operations are inspected
        // through get_operations/get_operation and invoked via run_operation.
        if (entry.value("kind", "") != "command" || entry.value("plugin", "") != "core" ||
            !entry.value("exposed", false)) {
            continue;
        }
        if (!entry.contains("mcp") || !entry.at("mcp").is_object() ||
            !entry.at("mcp").contains("name") ||
            !entry.at("mcp").contains("input_schema") ||
            !entry.at("mcp").at("input_schema").is_object()) {
            throw Error(ErrorCode::DatabaseError,
                        "semantic catalogue entry is missing its MCP name or input schema: " +
                            entry.value("canonical_id", std::string{}));
        }
        if (entry.value("label", std::string{}).empty() ||
            entry.value("definition", std::string{}).empty()) {
            throw Error(ErrorCode::DatabaseError,
                        "semantic catalogue entry is missing its public description: " +
                            entry.value("canonical_id", std::string{}));
        }
        std::string description = entry.value("label", "") + ": " + entry.value("definition", "");
        const auto guidance = entry.at("interface").value("guidance", "");
        if (!guidance.empty()) description += " Guidance: " + guidance;
        const auto model = entry.at("interface").value("invocation_model", "");
        if (!model.empty()) description += " Invocation model: " + model + ".";
        const bool read_only = !entry.at("effects").value("mutates_project", false);
        const auto &mcp = entry.at("mcp");
        const auto &input_schema = mcp.at("input_schema");
        Json tool{
            {"name", mcp.at("name")}, {"description", description}, {"inputSchema", input_schema},
            {"annotations", {{"title", entry.value("label", "")}, {"readOnlyHint", read_only},
                             {"destructiveHint", !read_only}}},
            {"_meta", {{"streamfind", entry.at("interface")}}}, {"effects", entry.at("effects")}
        };
        if (is_result_list_command(mcp.at("name").get<std::string>())) {
            tool["outputSchema"] = {
                {"type", "object"}, {"required", {"result_count", "results"}},
                {"properties", {{"result_count", {{"type", "integer"}, {"minimum", 0}}},
                                {"results", detail::mcp_output_schema(entry.at("result").at("schema"))}}}
            };
        }
        tools.push_back(std::move(tool));
    }
    return tools;
}

std::optional<Json> entries_json() {
    return catalogue().entries;
}

Json ontology_terms_json() {
    if (detail::runtime_document)
        return detail::runtime_document->value("ontology_terms", Json::array());
    const auto path = find_path();
    if (!path) return Json::array();
    const auto document = load_document(*path);
    return document ? document->value("ontology_terms", Json::array()) : Json::array();
}

std::optional<Json> methods_json() {
    const auto &entries = catalogue().entries;
    if (!entries) return std::nullopt;
    Json methods = Json::array();
    for (const auto &entry : *entries) {
        if (entry.value("kind", "") == "method") methods.push_back(entry);
    }
    return methods;
}

Json query_operations(std::string_view command, const Json &arguments) {
    if (command != "get_plugins" && command != "get_modules" &&
        command != "get_operations" && command != "get_operation")
        throw Error(ErrorCode::InvalidArgument,
                    "Unknown operation catalogue query: " + std::string(command));
    const auto entries = entries_json();
    if (!entries)
        throw Error(ErrorCode::DatabaseError, "operation catalogue is unavailable: " + load_error());

    const auto lower = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        });
        return value;
    };
    const auto search_matches = [&lower](const Json &entry, const std::string &search) {
        if (search.empty()) return true;
        const auto query = lower(search);
        for (const auto *field : {"canonical_id", "label", "module_id"}) {
            const auto value = lower(entry.value(field, ""));
            if (query.size() >= 4 && value.find(query) != std::string::npos) return true;
            std::string token;
            for (const auto character : value + " ") {
                if (std::isalnum(static_cast<unsigned char>(character))) token += character;
                else {
                    if (token == query) return true;
                    token.clear();
                }
            }
        }
        return false;
    };

    Json result = Json::array();
    std::set<std::string> values;
    for (const auto &entry : *entries) {
        const auto invocation_model = entry.value("interface", Json::object())
                                          .value("invocation_model", std::string{});
        const bool workflow_construct = invocation_model == "workflow_construct";
        if (entry.value("kind", "") != "operation" ||
            !entry.value("exposed", false) ||
            (!entry.value("executable", false) && !workflow_construct))
            continue;
        const auto plugin = entry.value("plugin", "");
        if (command != "get_plugins" && command != "get_operation" &&
            plugin != arguments.value("plugin", ""))
            continue;
        if (command == "get_plugins") values.insert(plugin);
        else if (command == "get_modules") values.insert(entry.value("module_id", ""));
        else if (command == "get_operations" &&
                 (arguments.value("module", "").empty() ||
                  entry.value("module_id", "") == arguments.value("module", "")) &&
                 search_matches(entry, arguments.value("search", "")))
            result.push_back(Json{{"canonical_id", entry.value("canonical_id", "")},
                                  {"asset_id", entry.value("asset_id", "")},
                                  {"label", entry.value("label", "")},
                                  {"plugin", plugin},
                                  {"plugin_label", entry.value("plugin_label", "")},
                                  {"plugin_short_label", entry.value("plugin_short_label", "")},
                                  {"module_id", entry.value("module_id", "")},
                                  {"module_label", entry.value("module_label", "")},
                                  {"module_short_label", entry.value("module_short_label", "")},
                                  {"operation_class", entry.value("operation_class", "")},
                                  {"operation_role", entry.value("operation_role", "")},
                                  {"definition", entry.value("definition", "")}});
        else if (command == "get_operation" &&
                 entry.value("canonical_id", "") == arguments.value("operation", ""))
            result.push_back(entry);
    }
    if (command == "get_plugins" || command == "get_modules")
        for (const auto &value : values) result.push_back(value);
    if (command == "get_operation" && result.empty())
        throw Error(ErrorCode::InvalidArgument,
                    "operation not found: " + arguments.value("operation", ""));
    return result;
}

std::string load_error() {
    return catalogue().error;
}

}  // namespace streamfind::catalogue
