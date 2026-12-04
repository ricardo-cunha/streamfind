#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "streamfind/project.hpp"

namespace streamfind::api {

/** @brief Project operations exposed to command-line and language adapters. */
enum class ProjectCommand {
    create,
    describe,
    get_workflow,
    get_workflow_execution,
    create_workflow_execution,
    get_execution,
    list_executions,
    transition_execution,
    cancel_execution,
    set_workflow,
    validate_workflow,
    validate,
    get_project_plugins,
    copy,
    run_workflow,
    get_project_configuration,
    set_project_configuration,
    get_scheduler_state,
    get_scheduler_settings,
    set_scheduler_settings,
    get_workflow_metadata,
    set_workflow_metadata,

    get_audit_trail,
    close,
    add_operation,
    update_operation,
    remove_operation,
    connect_operations,
    update_connection,
    remove_connection,
    get_result_inventory,
    get_current_result_inventory,
    request_result,
    resolve_operation_inputs,
    run_operation,
    list_workflow_demos,
    get_dependencies,
    install_dependencies,
    get_plugins,
    get_modules,
    get_operations,
    get_operation,
};

/** @brief Convert a command name to a ProjectCommand. */
STREAMFIND_CORE_API ProjectCommand command_from_string(std::string_view name);

/** Resolve a CLI command route declared by the semantic catalogue. */
STREAMFIND_CORE_API ProjectCommand command_from_cli_route(std::string_view route);

/** Public command IDs bound by the shared CLI/MCP API registry. */
STREAMFIND_CORE_API std::vector<std::string> registered_command_ids();

/**
 * @brief Execute one JSON request against a Project.
 *
 * Requests use `project_path` to select a project. Commands
 * that modify a workflow additionally require a `workflow` JSON value.
 * Results are JSON objects suitable for direct CLI output.
 *
 * @param command Project operation to execute.
 * @param request JSON request object.
 * @param registry Registry used for operation-graph validation and execution.
 * @return JSON command result.
 * @throws Error if the request or Project operation is invalid.
 */
STREAMFIND_CORE_API Json run(ProjectCommand command, const Json &request,
                             const OperationRegistry &registry);

/** Execute a scheduler command from the canonical JSON contract used by CLI and MCP. */
STREAMFIND_CORE_API Json run_scheduler_command(std::string_view command,
                                              const Json &arguments);

}
