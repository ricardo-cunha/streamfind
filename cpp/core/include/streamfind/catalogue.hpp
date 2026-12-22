#pragma once

#include "streamfind/project.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * @file catalogue.hpp
 * @brief Read-only access to the semantic catalogue knowledge base
 *        (the native build-tree semantic catalogue).
 *
 * The catalogue is the runtime replacement for the former embedded
 * generated_metadata.hpp literals. Every method/operation document is one row
 * of `catalogue_entries`; this module opens the database read-only (search
 * chain: STREAMFIND_CATALOGUE env -> next to the executable -> install data
 * dir), reconstructs the entry documents, and serves the MCP tool list and the
 * registration views.
 */

namespace streamfind::catalogue {

inline bool is_result_list_command(std::string_view name) {
    return name == "get_current_result_inventory" || name == "get_result_inventory" ||
           name == "request_result";
}

/** @brief Resolve the catalogue.duckdb path via the runtime search chain. */
STREAMFIND_CORE_API std::optional<std::string> find_path();
STREAMFIND_CORE_API std::optional<std::string> find_core_path();

/** @brief Pin the process catalogue path used by manifest lookups. */
STREAMFIND_CORE_API void set_runtime_path(const std::string &path);
STREAMFIND_CORE_API void set_runtime_document(Json document);
STREAMFIND_CORE_API std::optional<Json> load_document(const std::string &path);

/**
 * @brief Load (and cache) the catalogue entries as a JSON array of entry
 *        documents (same shape as catalogue.json `entries`).
 * @param path Explicit database path; when nullopt the runtime search chain
 *        is used.
 * @return The entries array, or nullopt when the database cannot be located
 *         or read (see load_error() for the reason).
 */
STREAMFIND_CORE_API std::optional<Json> load(const std::optional<std::string> &path = std::nullopt);

/** Return the declared plugin and module IDs for an operation. */
STREAMFIND_CORE_API std::optional<std::pair<std::string, std::string>> operation_owner(std::string_view id);

/** @brief Validate and merge one plugin catalogue into a base snapshot. */
STREAMFIND_CORE_API Json import_plugin_catalogue(
    const Json &base,
    const Json &plugin,
    std::string_view expected_plugin,
    const std::vector<std::string> &expected_modules,
    std::string_view expected_namespace);

/**
 * @brief MCP tool definitions for exposed API commands (kind='command').
 *        Plugin operations are discovered through catalogue queries and
 *        invoked by the generic run_operation command.
 */
STREAMFIND_CORE_API std::optional<Json> tools_json();

/** @brief All entry documents, for the registry auto-registration loops. */
STREAMFIND_CORE_API std::optional<Json> entries_json();
/** Return the declared ontology terms from the active catalogue. */
STREAMFIND_CORE_API Json ontology_terms_json();
STREAMFIND_CORE_API std::optional<Json> table_manifest_json(const std::string &plugin,
                                                            const std::string &module_id);
STREAMFIND_CORE_API std::optional<Json> project_database_table_manifest_json(
    const std::string &plugin, const std::string &module_id);

/**
 * @brief Method contract documents (kind='method'), for available-methods
 *        queries and workflow assembly.
 */
STREAMFIND_CORE_API std::optional<Json> methods_json();

/** Execute the shared read-only operation catalogue queries used by CLI and MCP. */
STREAMFIND_CORE_API Json query_operations(std::string_view command,
                                         const Json &arguments);

/** @brief Human-readable reason for the most recent load failure. */
STREAMFIND_CORE_API std::string load_error();

}  // namespace streamfind::catalogue
