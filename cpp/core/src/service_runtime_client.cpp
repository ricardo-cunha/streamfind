#include "streamfind/service_runtime_client.hpp"
#include "streamfind/project_layout.hpp"

#include "streamfind/service/service_discovery.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace streamfind::service {

ServiceHttpError::ServiceHttpError(int status_code, data_proxy::Json response_body)
    : std::runtime_error(response_body.is_object()
          ? response_body.value("error", "service request failed")
          : "service returned HTTP " + std::to_string(status_code)),
      status_code_(status_code), response_body_(std::move(response_body)) {}

namespace detail {

struct Endpoint {
    std::string host;
    std::uint16_t port{0};
};

std::uint32_t request_timeout_seconds() {
    constexpr std::uint32_t default_timeout = 300;
    const auto *configured = std::getenv("STREAMFIND_SERVICE_REQUEST_TIMEOUT_SECONDS");
    if (configured == nullptr || *configured == '\0') return default_timeout;
    char *end = nullptr;
    const auto value = std::strtoul(configured, &end, 10);
    if (end == configured || *end != '\0' || value < 1 || value > 86400)
        throw std::runtime_error("STREAMFIND_SERVICE_REQUEST_TIMEOUT_SECONDS must be between 1 and 86400");
    return static_cast<std::uint32_t>(value);
}

void set_socket_timeouts(std::intptr_t socket, std::uint32_t timeout_seconds) {
#ifdef _WIN32
    const DWORD timeout = static_cast<DWORD>(timeout_seconds * 1000ull);
    if (setsockopt(static_cast<SOCKET>(socket), SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char *>(&timeout), sizeof(timeout)) != 0 ||
        setsockopt(static_cast<SOCKET>(socket), SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char *>(&timeout), sizeof(timeout)) != 0)
        throw std::runtime_error("unable to set streamfind service request timeout");
#else
    const timeval timeout{static_cast<time_t>(timeout_seconds), 0};
    if (setsockopt(static_cast<int>(socket), SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) != 0 ||
        setsockopt(static_cast<int>(socket), SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) != 0)
        throw std::runtime_error("unable to set streamfind service request timeout");
#endif
}

Endpoint parse_endpoint(const std::string &value) {
    constexpr std::string_view prefix = "http://";
    if (!value.starts_with(prefix)) throw std::runtime_error("unsupported service endpoint: " + value);
    const auto authority = value.substr(prefix.size());
    const auto separator = authority.rfind(':');
    if (separator == std::string::npos) throw std::runtime_error("service endpoint has no port: " + value);
    const auto port = std::stoul(authority.substr(separator + 1));
    if (port > 65535) throw std::runtime_error("service endpoint has an invalid port: " + value);
    return {authority.substr(0, separator), static_cast<std::uint16_t>(port)};
}

void close_socket(std::intptr_t socket) {
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(socket));
#else
    close(static_cast<int>(socket));
#endif
}

data_proxy::Json project_configuration_from_response(const data_proxy::Json &response) {
    if (!response.is_object() || !response.contains("scheduler_settings") ||
        !response.at("scheduler_settings").is_object() ||
        !response.contains("configuration_revision") ||
        !response.at("configuration_revision").is_number_integer())
        throw std::runtime_error("service returned an invalid project configuration response");
    return data_proxy::Json{{"configuration_schema_version", 2},
        {"configuration_revision", response.at("configuration_revision")},
        {"scheduler", response.at("scheduler_settings")}};
}

void send_all(std::intptr_t socket, const std::string &value) {
    std::size_t offset = 0;
    while (offset < value.size()) {
#ifdef _WIN32
        const auto sent = send(static_cast<SOCKET>(socket), value.data() + offset,
                               static_cast<int>(value.size() - offset), 0);
#else
        const auto sent = send(static_cast<int>(socket), value.data() + offset,
                               value.size() - offset, 0);
#endif
        if (sent <= 0) throw std::runtime_error("service connection closed while sending request");
        offset += static_cast<std::size_t>(sent);
    }
}

Json request(const Endpoint &endpoint, const std::string &method,
             const std::string &path, const Json &payload = Json::object(),
             const std::vector<std::string> &headers = {}) {
    const auto timeout_seconds = request_timeout_seconds();
#ifdef _WIN32
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0)
        throw std::runtime_error("service connection initialization failed");
    const auto cleanup = [] { WSACleanup(); };
    const auto socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET) { cleanup(); throw std::runtime_error("unable to create service connection"); }
#else
    const auto socket_handle = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_handle < 0) throw std::runtime_error("unable to create service connection");
#endif
    try {
        set_socket_timeouts(static_cast<std::intptr_t>(socket_handle), timeout_seconds);
    } catch (...) {
        close_socket(static_cast<std::intptr_t>(socket_handle));
#ifdef _WIN32
        cleanup();
#endif
        throw;
    }
    bool socket_closed = false;
    const auto close = [&] {
        if (socket_closed) return;
        close_socket(static_cast<std::intptr_t>(socket_handle));
#ifdef _WIN32
        cleanup();
#endif
        socket_closed = true;
    };
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint.port);
    if (inet_pton(AF_INET, endpoint.host.c_str(), &address.sin_addr) != 1 ||
        connect(socket_handle, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0) {
        close();
        throw std::runtime_error("service did not respond");
    }
    const auto body = method == "POST" ? payload.dump() : std::string{};
    std::string message = method + " " + path + " HTTP/1.1\r\nHost: " + endpoint.host + ":" +
                          std::to_string(endpoint.port) +
                          "\r\nConnection: close\r\n";
    for (const auto &header : headers) message += header + "\r\n";
    if (method == "POST")
        message += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    message += "\r\n" + body;
    try {
        send_all(static_cast<std::intptr_t>(socket_handle), message);
        std::string response;
        std::array<char, 8192> buffer{};
        for (;;) {
#ifdef _WIN32
            const auto count = recv(socket_handle, buffer.data(), static_cast<int>(buffer.size()), 0);
#else
            const auto count = recv(socket_handle, buffer.data(), buffer.size(), 0);
#endif
            if (count < 0) {
#ifdef _WIN32
                const auto socket_error = WSAGetLastError();
                if (socket_error == WSAETIMEDOUT || socket_error == WSAEWOULDBLOCK)
#else
                if (errno == EAGAIN || errno == EWOULDBLOCK)
#endif
                    throw std::runtime_error("streamfind service request timed out after " +
                                             std::to_string(timeout_seconds) + " seconds");
                throw std::runtime_error("streamfind service connection failed while receiving a response");
            }
            if (count == 0) break;
            response.append(buffer.data(), static_cast<std::size_t>(count));
        }
        const auto separator = response.find("\r\n\r\n");
        if (separator == std::string::npos) throw std::runtime_error("invalid service response");
        const auto status_end = response.find(' ');
        const auto status = status_end == std::string::npos ? 0 : std::stoi(response.substr(status_end + 1, 3));
        const auto response_body = response.substr(separator + 4);
        if (status < 200 || status >= 300) {
            const auto error = Json::parse(response_body, nullptr, false);
            throw ServiceHttpError(status, error.is_discarded()
                ? Json{{"error", "service returned an invalid error response"}}
                : error);
        }
        const auto parsed = response_body.empty() ? Json::object() : Json::parse(response_body);
        close();
        return parsed;
    } catch (...) {
        close();
        throw;
    }
}

std::string create_session_id() {
    return "client-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

struct PackageService {
    Endpoint endpoint;
    std::vector<std::string> headers;
};

PackageService package_service() {
    if (const auto *configured = std::getenv("STREAMFIND_SERVICE_ENDPOINT");
        configured != nullptr && *configured != '\0')
        return {parse_endpoint(configured), {}};

    std::vector<ServiceDiscoveryRecord> candidates;
    for (const auto &path : ServiceDiscovery::record_paths()) {
        try {
            auto record = ServiceDiscovery::read(path);
            if (record.state == "ready") candidates.push_back(std::move(record));
        } catch (const std::exception &) {
            // Ignore stale or unreadable records; the selected service is checked below.
        }
    }
    if (candidates.empty())
        throw std::runtime_error("no ready streamfind service is available in this package scope");
    if (candidates.size() != 1)
        throw std::runtime_error("multiple streamfind services are available; select one service scope");
    return {parse_endpoint(candidates.front().endpoint),
            {"X-streamfind-Token: " + candidates.front().token}};
}

}  // namespace detail

Json list_workflow_demos() {
    const auto service = detail::package_service();
    return detail::request(service.endpoint, "GET", "/workflow-demos",
                           Json::object(), service.headers);
}

Json get_dependencies() {
    const auto service = detail::package_service();
    const auto response = detail::request(service.endpoint, "GET", "/dependencies",
                                          Json::object(), service.headers);
    if (!response.is_object() || !response.contains("dependencies") ||
        !response.at("dependencies").is_array())
        throw std::runtime_error("service returned an invalid dependency inventory");
    return response.at("dependencies");
}

Json install_dependencies(const Json &request) {
    if (!request.is_object() || !request.value("allow_network", false))
        throw std::invalid_argument("install_dependencies requires allow_network=true");
    if (!request.contains("dependency_ids") || !request.at("dependency_ids").is_array())
        throw std::invalid_argument("install_dependencies requires dependency_ids as an array");
    if (request.at("dependency_ids").empty() ||
        !std::all_of(request.at("dependency_ids").begin(), request.at("dependency_ids").end(),
            [](const auto &id) { return id.is_string() && !id.template get<std::string>().empty(); }))
        throw std::invalid_argument("dependency_ids must contain at least one nonempty string ID");
    const auto service = detail::package_service();
    return detail::request(service.endpoint, "POST", "/dependencies/install",
                           request, service.headers);
}

Json list_services() {
    Json services = Json::array();
    for (const auto &path : ServiceDiscovery::record_paths()) {
        try {
            const auto record = ServiceDiscovery::read(path);
            Json result = record.to_json();
            result.erase("token");
            result["record_path"] = path.string();
            try {
                const auto session = detail::request(detail::parse_endpoint(record.endpoint), "GET", "/session",
                                                     Json::object(), {"X-streamfind-Token: " + record.token});
                result["health"] = "healthy";
                result["session"] = session;
                if (session.contains("projects")) result["projects"] = session.at("projects");
            } catch (const std::exception &error) {
                result["health"] = "unreachable";
                result["diagnostic"] = error.what();
            }
            services.push_back(std::move(result));
        } catch (const std::exception &error) {
            services.push_back(Json{{"health", "invalid"}, {"record_path", path.string()},
                                    {"diagnostic", error.what()}});
        }
    }
    return services;
}

Json probe_service_endpoint(const std::string &endpoint_value) {
    const auto endpoint = detail::parse_endpoint(endpoint_value);
    const auto session = detail::request(endpoint, "GET", "/session");
    return Json{{"endpoint", endpoint_value}, {"health", "healthy"}, {"session", session}};
}

Json stop_service(const std::string &instance_id) {
    const auto paths = ServiceDiscovery::record_paths();
    std::filesystem::path selected;
    for (const auto &path : paths) {
        const auto record = ServiceDiscovery::read(path);
        if (instance_id.empty() || record.service_instance_id == instance_id) {
            if (!selected.empty()) throw std::runtime_error("multiple streamfind services are running; specify an instance ID");
            selected = path;
        }
    }
    if (selected.empty()) throw std::runtime_error("no streamfind service is running");
    const auto record = ServiceDiscovery::read(selected);
    return detail::request(detail::parse_endpoint(record.endpoint), "POST", "/service/stop",
                           Json{{"instance_id", record.service_instance_id}},
                           {"X-streamfind-Token: " + record.token});
}

ServiceProjectAttachment attach_project(const std::filesystem::path &project_path) {
    const auto layout = ProjectLayout::from_container(project_path);
    std::error_code error;
    const auto canonical = path_to_utf8(layout.container());
    std::string last_error;
    struct Candidate { std::string instance_id; std::string endpoint; };
    std::vector<Candidate> candidates;
    if (const auto *override_endpoint = std::getenv("STREAMFIND_SERVICE_ENDPOINT");
        override_endpoint != nullptr && *override_endpoint != '\0') {
        candidates.push_back({"explicit-endpoint", override_endpoint});
    } else {
        for (const auto &path : ServiceDiscovery::record_paths()) {
            try {
                const auto record = ServiceDiscovery::read(path);
                if (record.state == "ready")
                    candidates.push_back({record.service_instance_id, record.endpoint});
            } catch (const std::exception &caught) {
                last_error = caught.what();
            }
        }
    }
    for (const auto &candidate : candidates) {
        try {
            const auto endpoint = detail::parse_endpoint(candidate.endpoint);
            const auto projects = detail::request(endpoint, "GET", "/projects");
            for (const auto &project : projects.value("projects", Json::array())) {
                std::error_code project_error;
                if (path_to_utf8(std::filesystem::weakly_canonical(
                        path_from_utf8(project.value("project_path", "")), project_error)) == canonical)
                    return {candidate.instance_id, candidate.endpoint, endpoint.port,
                            project.value("session_id", std::string{})};
            }
            const auto response = detail::request(endpoint, "POST", "/projects",
                Json{{"mode", "open"}, {"session_id", detail::create_session_id()},
                     {"project_path", path_to_utf8(layout.container())}});
            return {candidate.instance_id, candidate.endpoint, endpoint.port,
                    response.value("session_id", std::string{})};
        } catch (const std::exception &caught) {
            last_error = caught.what();
        }
    }
    throw std::runtime_error(last_error.empty()
        ? "no running streamfind service is available"
        : "unable to attach project to streamfind service: " + last_error);
}

ServiceProjectAttachment create_project(const std::filesystem::path &project_path,
                                        const data_proxy::Json &workflow_metadata) {
    std::string last_error;
    struct Candidate { std::string instance_id; std::string endpoint; };
    std::vector<Candidate> candidates;
    if (const auto *override_endpoint = std::getenv("STREAMFIND_SERVICE_ENDPOINT");
        override_endpoint != nullptr && *override_endpoint != '\0') {
        candidates.push_back({"explicit-endpoint", override_endpoint});
    } else {
        for (const auto &path : ServiceDiscovery::record_paths()) {
            try {
                const auto record = ServiceDiscovery::read(path);
                if (record.state == "ready")
                    candidates.push_back({record.service_instance_id, record.endpoint});
            } catch (const std::exception &caught) { last_error = caught.what(); }
        }
    }
    for (const auto &candidate : candidates) {
        try {
            const auto endpoint = detail::parse_endpoint(candidate.endpoint);
            const auto response = detail::request(endpoint, "POST", "/projects",
                data_proxy::Json{{"mode", "create"},
                                 {"session_id", detail::create_session_id()},
                                 {"project_path", path_to_utf8(ProjectLayout::from_container(project_path).container())},
                                 {"workflow_metadata", workflow_metadata}});
            return {candidate.instance_id, candidate.endpoint, endpoint.port,
                    response.value("session_id", std::string{})};
        } catch (const std::exception &caught) { last_error = caught.what(); }
    }
    throw std::runtime_error(last_error.empty()
        ? "no running streamfind service is available"
        : "unable to create project in streamfind service: " + last_error);
}

data_proxy::Json get_workflow(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    const auto response = detail::request(endpoint, "GET",
                                          "/projects/" + attachment.session_id + "/workflow");
    if (!response.contains("workflow"))
        throw std::runtime_error("service workflow response is missing its definition");
    return response.at("workflow");
}

data_proxy::Json resolve_workflow_inputs(const ServiceProjectAttachment &attachment,
                                         const std::string &operation_id) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (operation_id.empty()) throw std::invalid_argument("operation_id is required");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/workflow/inputs",
                           data_proxy::Json{{"operation_id", operation_id}});
}

data_proxy::Json start_workflow(const ServiceProjectAttachment &attachment,
                                const std::string &execution_mode) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/workflow/run",
                           data_proxy::Json{{"execution_mode", execution_mode}});
}

data_proxy::Json workflow_snapshot(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET",
                           "/projects/" + attachment.session_id + "/workflow/state");
}

data_proxy::Json cancel_workflow(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/workflow/cancel");
}

data_proxy::Json cancel_operation(const ServiceProjectAttachment &attachment,
                                  const std::string &operation_instance) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (operation_instance.empty()) throw std::invalid_argument("operation_instance is required");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/operations/" + operation_instance + "/cancel");
}

data_proxy::Json close_project(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "DELETE",
                           "/projects/" + attachment.session_id);
}

data_proxy::Json run_operation(const ServiceProjectAttachment &attachment,
                               const std::string &operation_id,
                               const data_proxy::Json &parameters,
                               const std::string &operation_instance,
                               const data_proxy::Json &inputs) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (operation_id.empty()) throw std::invalid_argument("operation_id is required");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    data_proxy::Json payload = data_proxy::Json::object();
    if (parameters.is_object())
        payload["parameters"] = parameters;
    else
        payload["parameters"] = data_proxy::Json::object();
    if (!operation_instance.empty()) payload["operation_instance"] = operation_instance;
    if (!inputs.is_null()) payload["inputs"] = inputs;
    const auto response = detail::request(endpoint, "POST",
                                           "/projects/" + attachment.session_id + "/operations/" + operation_id,
                                           payload);
    return response.value("result", response);
}

data_proxy::Json start_operation(const ServiceProjectAttachment &attachment,
                                 const std::string &operation_id,
                                 const data_proxy::Json &parameters,
                                 const std::string &operation_instance,
                                 const data_proxy::Json &inputs, const data_proxy::Json &scope) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (operation_id.empty()) throw std::invalid_argument("operation_id is required");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    data_proxy::Json payload{{"parameters", parameters.is_object() ? parameters : data_proxy::Json::object()}};
    if (!operation_instance.empty()) payload["operation_instance"] = operation_instance;
    if (!inputs.is_null()) payload["inputs"] = inputs;
    if (!scope.is_null()) payload["scope"] = scope;
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/operations/" + operation_id + "/run",
                           payload);
}

data_proxy::Json operation_snapshot(const ServiceProjectAttachment &attachment,
                                    const std::string &operation_instance) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (operation_instance.empty()) throw std::invalid_argument("operation_instance is required");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET",
                           "/projects/" + attachment.session_id + "/operations/" + operation_instance + "/state");
}

data_proxy::Json validate_workflow(const ServiceProjectAttachment &attachment,
                                   const data_proxy::Json &workflow) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    data_proxy::Json payload = data_proxy::Json::object();
    if (!workflow.is_null()) payload["workflow"] = workflow;
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/workflow/validate", payload);
}

data_proxy::Json save_workflow(const ServiceProjectAttachment &attachment,
                               const data_proxy::Json &workflow,
                               bool require_connected_inputs) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/workflow" +
                               (require_connected_inputs ? "" : "?require_connected_inputs=false"), workflow);
}

data_proxy::Json get_project(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    const auto response = detail::request(endpoint, "GET", "/projects");
    for (const auto &project : response.value("projects", data_proxy::Json::array()))
        if (project.value("session_id", std::string{}) == attachment.session_id) return project;
    throw std::runtime_error("service project session disappeared");
}

data_proxy::Json get_project_configuration(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::project_configuration_from_response(detail::request(endpoint, "GET",
        "/projects/" + attachment.session_id + "/configuration"));
}

data_proxy::Json get_scheduler_state(const ServiceProjectAttachment &attachment,
                                     std::size_t history_limit,
                                     std::size_t history_offset) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    if (history_limit == 0 || history_limit > 1000)
        throw std::invalid_argument("scheduler history_limit must be between 1 and 1000");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET",
                           "/projects/" + attachment.session_id + "/scheduler?history_limit=" +
                               std::to_string(history_limit) + "&history_offset=" +
                               std::to_string(history_offset));
}

data_proxy::Json set_project_configuration(const ServiceProjectAttachment &attachment,
                                           const data_proxy::Json &configuration,
                                           std::int64_t configuration_revision) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    if (!configuration.is_object() || !configuration.contains("scheduler") ||
        !configuration.at("scheduler").is_object())
        throw std::invalid_argument("project configuration must contain the complete scheduler settings object");
    return detail::project_configuration_from_response(detail::request(endpoint, "POST",
        "/projects/" + attachment.session_id + "/configuration",
        data_proxy::Json{{"scheduler_settings", configuration.at("scheduler")},
                         {"configuration_revision", configuration_revision}}));
}

data_proxy::Json get_audit_trail(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET",
                           "/projects/" + attachment.session_id + "/audit");
}

data_proxy::Json copy_project(const ServiceProjectAttachment &attachment,
                              const std::filesystem::path &destination_project_path) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/copy",
                           data_proxy::Json{{"destination_project_path", path_to_utf8(ProjectLayout::from_container(destination_project_path).container())}});
}

data_proxy::Json get_results(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET", "/projects/" + attachment.session_id + "/results")
        .value("results", data_proxy::Json::array());
}

data_proxy::Json get_current_results(const ServiceProjectAttachment &attachment) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "GET", "/projects/" + attachment.session_id + "/results/current")
        .value("results", data_proxy::Json::array());
}

data_proxy::Json get_result_data(const ServiceProjectAttachment &attachment,
                                 const data_proxy::Json &request) {
    if (attachment.port == 0 || attachment.session_id.empty())
        throw std::invalid_argument("service project attachment is incomplete");
    const auto endpoint = detail::parse_endpoint(attachment.endpoint);
    return detail::request(endpoint, "POST",
                           "/projects/" + attachment.session_id + "/results/data", request);
}

}  // namespace streamfind::service
