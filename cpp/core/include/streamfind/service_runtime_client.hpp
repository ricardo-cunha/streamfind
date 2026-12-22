#pragma once

#include "streamfind/export.hpp"
#include "streamfind/data_proxy_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace streamfind::service {

/** HTTP failure returned by the local service, including structured error details. */
class STREAMFIND_CORE_API ServiceHttpError final : public std::runtime_error {
public:
    ServiceHttpError(int status_code, data_proxy::Json response_body);
    int status_code() const noexcept { return status_code_; }
    const data_proxy::Json &response_body() const noexcept { return response_body_; }

private:
    int status_code_;
    data_proxy::Json response_body_;
};

struct STREAMFIND_CORE_API ServiceProjectAttachment {
    std::string service_instance_id;
    std::string endpoint;
    std::uint16_t port{0};
    std::string session_id;
};

/** A sanitized view of one locally discovered service and its live health. */
STREAMFIND_CORE_API data_proxy::Json list_services();
/** Probe a configured service endpoint without selecting or starting a local service. */
STREAMFIND_CORE_API data_proxy::Json probe_service_endpoint(const std::string &endpoint);
/** Read package workflow demos from the running service. */
STREAMFIND_CORE_API data_proxy::Json list_workflow_demos();
/** Read dependencies declared by plugins loaded in the running service. */
STREAMFIND_CORE_API data_proxy::Json get_dependencies();
/** Install explicitly selected dependencies through the running service. */
STREAMFIND_CORE_API data_proxy::Json install_dependencies(
    const data_proxy::Json &request);

/** Stop one service, or the unique healthy service when instance_id is empty. */
STREAMFIND_CORE_API data_proxy::Json stop_service(const std::string &instance_id = {});

/** Attach a project to an already running local streamfind service. */
STREAMFIND_CORE_API ServiceProjectAttachment attach_project(
    const std::filesystem::path &project_path);

STREAMFIND_CORE_API ServiceProjectAttachment create_project(
    const std::filesystem::path &project_path,
    const data_proxy::Json &workflow_metadata = data_proxy::Json::object());

STREAMFIND_CORE_API data_proxy::Json get_workflow(const ServiceProjectAttachment &attachment);
STREAMFIND_CORE_API data_proxy::Json resolve_workflow_inputs(
    const ServiceProjectAttachment &attachment, const std::string &operation_id);

STREAMFIND_CORE_API data_proxy::Json start_workflow(
    const ServiceProjectAttachment &attachment,
    const std::string &execution_mode = "detailed");

STREAMFIND_CORE_API data_proxy::Json workflow_snapshot(
    const ServiceProjectAttachment &attachment);

STREAMFIND_CORE_API data_proxy::Json cancel_workflow(
    const ServiceProjectAttachment &attachment);

STREAMFIND_CORE_API data_proxy::Json cancel_operation(
    const ServiceProjectAttachment &attachment,
    const std::string &operation_instance);

STREAMFIND_CORE_API data_proxy::Json close_project(
    const ServiceProjectAttachment &attachment);

STREAMFIND_CORE_API data_proxy::Json run_operation(
    const ServiceProjectAttachment &attachment,
    const std::string &operation_id,
    const data_proxy::Json &parameters = data_proxy::Json::object(),
    const std::string &operation_instance = {},
    const data_proxy::Json &inputs = nullptr);

STREAMFIND_CORE_API data_proxy::Json start_operation(
    const ServiceProjectAttachment &attachment,
    const std::string &operation_id,
    const data_proxy::Json &parameters = data_proxy::Json::object(),
    const std::string &operation_instance = {},
    const data_proxy::Json &inputs = nullptr,
    const data_proxy::Json &scope = nullptr);

STREAMFIND_CORE_API data_proxy::Json operation_snapshot(
    const ServiceProjectAttachment &attachment,
    const std::string &operation_instance);

STREAMFIND_CORE_API data_proxy::Json validate_workflow(
    const ServiceProjectAttachment &attachment, const data_proxy::Json &workflow = nullptr);

STREAMFIND_CORE_API data_proxy::Json save_workflow(
    const ServiceProjectAttachment &attachment, const data_proxy::Json &workflow,
    bool require_connected_inputs = true);

STREAMFIND_CORE_API data_proxy::Json get_project(const ServiceProjectAttachment &attachment);
STREAMFIND_CORE_API data_proxy::Json get_project_configuration(const ServiceProjectAttachment &attachment);
STREAMFIND_CORE_API data_proxy::Json get_scheduler_state(
    const ServiceProjectAttachment &attachment, std::size_t history_limit = 100,
    std::size_t history_offset = 0);
STREAMFIND_CORE_API data_proxy::Json set_project_configuration(
    const ServiceProjectAttachment &attachment, const data_proxy::Json &configuration,
    std::int64_t configuration_revision);
STREAMFIND_CORE_API data_proxy::Json get_audit_trail(
    const ServiceProjectAttachment &attachment);
STREAMFIND_CORE_API data_proxy::Json copy_project(
    const ServiceProjectAttachment &attachment,
    const std::filesystem::path &destination_project_path);

STREAMFIND_CORE_API data_proxy::Json get_results(const ServiceProjectAttachment &attachment);

STREAMFIND_CORE_API data_proxy::Json get_current_results(const ServiceProjectAttachment &attachment);

STREAMFIND_CORE_API data_proxy::Json get_result_data(
    const ServiceProjectAttachment &attachment, const data_proxy::Json &request);

}  // namespace streamfind::service
