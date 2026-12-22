#include "streamfind/service/service_discovery.hpp"
#include "streamfind/service_runtime_client.hpp"
#include "streamfind/api.hpp"
#include "streamfind/catalogue.hpp"

#include <cstdlib>
#include "streamfind/service_configuration.hpp"
#include "streamfind/service_port.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <string>
#include <vector>
#include <thread>
#include <type_traits>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace streamfind::service_cli::detail {

struct Endpoint {
    std::string host;
    std::uint16_t port{0};
};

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

bool process_is_running(std::uint64_t process_id) {
    if (process_id == 0) return false;
#ifdef _WIN32
    const auto process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(process_id));
    if (process == nullptr) return false;
    const auto running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return running;
#else
    if (kill(static_cast<pid_t>(process_id), 0) == 0) return true;
    return errno == EPERM;
#endif
}

void set_socket_timeouts(std::intptr_t socket) {
#ifdef _WIN32
    const DWORD timeout = 2000;
    setsockopt(static_cast<SOCKET>(socket), SOL_SOCKET, SO_SNDTIMEO,
               reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    setsockopt(static_cast<SOCKET>(socket), SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char *>(&timeout), sizeof(timeout));
#else
    const timeval timeout{2, 0};
    setsockopt(static_cast<int>(socket), SOL_SOCKET, SO_SNDTIMEO,
               &timeout, sizeof(timeout));
    setsockopt(static_cast<int>(socket), SOL_SOCKET, SO_RCVTIMEO,
               &timeout, sizeof(timeout));
#endif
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

std::string request(const Endpoint &endpoint, const std::string &method,
                    const std::string &path, const std::vector<std::string> &headers = {}) {
#ifdef _WIN32
    const auto socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET) throw std::runtime_error("unable to create service connection");
#else
    const auto socket_handle = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_handle < 0) throw std::runtime_error("unable to create service connection");
#endif
    set_socket_timeouts(static_cast<std::intptr_t>(socket_handle));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = inet_addr(endpoint.host.c_str());
    address.sin_port = htons(endpoint.port);
    if (connect(socket_handle, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0) {
        close_socket(static_cast<std::intptr_t>(socket_handle));
        throw std::runtime_error("service did not respond");
    }
    std::string message = method + " " + path + " HTTP/1.1\r\nHost: " + endpoint.host + ":" +
                          std::to_string(endpoint.port) +
                          "\r\nConnection: close\r\n";
    for (const auto &header : headers) message += header + "\r\n";
    message += "\r\n";
    try {
        send_all(static_cast<std::intptr_t>(socket_handle), message);
        std::string response;
        std::array<char, 4096> buffer{};
        for (;;) {
#ifdef _WIN32
            const auto count = recv(socket_handle, buffer.data(), static_cast<int>(buffer.size()), 0);
#else
            const auto count = recv(socket_handle, buffer.data(), buffer.size(), 0);
#endif
            if (count <= 0) break;
            response.append(buffer.data(), static_cast<std::size_t>(count));
        }
        close_socket(static_cast<std::intptr_t>(socket_handle));
        const auto separator = response.find("\r\n\r\n");
        if (separator == std::string::npos) throw std::runtime_error("invalid service response");
        const auto status_end = response.find(' ');
        const auto status = status_end == std::string::npos ? 0 : std::stoi(response.substr(status_end + 1, 3));
        if (status < 200 || status >= 300) {
            const auto body = response.substr(separator + 4);
            const auto error = Json::parse(body, nullptr, false);
            if (error.is_object() && error.contains("error") && error.at("error").is_string())
                throw std::runtime_error("service returned HTTP " + std::to_string(status) + ": " +
                                         error.at("error").get<std::string>());
            throw std::runtime_error("service returned HTTP " + std::to_string(status));
        }
        return response.substr(separator + 4);
    } catch (...) {
        close_socket(static_cast<std::intptr_t>(socket_handle));
        throw;
    }
}

Json status_for(const std::filesystem::path &path) {
    const auto record = streamfind::service::ServiceDiscovery::read(path);
    Json result = record.to_json();
    result.erase("token");
    result["record_path"] = path.string();
    try {
        const auto session = Json::parse(request(parse_endpoint(record.endpoint), "GET", "/health",
                                                 {"X-streamfind-Token: " + record.token}));
        const auto serving_instance = session.value("service_instance", Json::object())
                                          .value("service_instance_id", std::string{});
        if (!serving_instance.empty() && serving_instance != record.service_instance_id)
            throw std::runtime_error("endpoint is serving service instance " + serving_instance +
                                     ", not " + record.service_instance_id);
        result["health"] = session.value("health", std::string{"healthy"});
        result["state"] = session.value("state", std::string{"ready"});
        result["active_workers"] = session.value("active_workers", std::size_t{0});
        result["active_workflows"] = session.value("active_workflows", std::size_t{0});
        result["alive"] = session.value("alive", true);
        result["ready"] = session.value("ready", true);
        Json attached_projects = Json::array();
        for (std::size_t index = 0; index < session.value("attached_projects", std::size_t{0}); ++index)
            attached_projects.push_back(Json::object());
        result["session"] = Json{{"projects", std::move(attached_projects)}};
    } catch (const std::exception &error) {
        result["health"] = "unreachable";
        result["diagnostic"] = error.what();
    }
    return result;
}

std::vector<Json> services() {
    std::vector<Json> result;
    for (const auto &path : streamfind::service::ServiceDiscovery::record_paths()) {
        try { result.push_back(status_for(path)); }
        catch (const std::exception &error) {
            result.push_back(Json{{"health", "invalid"}, {"record_path", path.string()}, {"diagnostic", error.what()}});
        }
    }
    return result;
}

std::filesystem::path package_root(const char *executable) {
    auto root = std::filesystem::absolute(executable).parent_path();
    if (root.filename() == "bin") root = root.parent_path();
    return root;
}

std::filesystem::path tray_executable(const char *executable) {
    const auto root = package_root(executable);
#ifdef _WIN32
    const auto packaged = root / "bin" / "streamfind-tray.exe";
    const auto development = root / "streamfind-tray.exe";
#else
    const auto packaged = root / "bin" / "streamfind-tray";
    const auto development = root / "streamfind-tray";
#endif
    if (std::filesystem::exists(packaged)) return packaged;
    if (std::filesystem::exists(development)) return development;
    throw std::runtime_error("streamfind-tray executable is missing");
}

void start_tray_process(const char *executable) {
    const auto tray = tray_executable(executable);
#ifdef _WIN32
    const auto result = ShellExecuteA(nullptr, "open", tray.string().c_str(), nullptr,
                                      tray.parent_path().string().c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<std::intptr_t>(result) <= 32)
        throw std::runtime_error("unable to start streamfind-tray");
#else
    const auto child = fork();
    if (child < 0) throw std::runtime_error("unable to start streamfind-tray");
    if (child == 0) {
        setsid();
        execl(tray.c_str(), tray.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
#endif
}

streamfind::ServiceConfiguration configured_service_configuration(const char *executable) {
    const auto root = package_root(executable);
    const auto packaged = root / "bin" / "streamfind.json";
    const auto development = root / "streamfind.json";
    return streamfind::load_service_configuration(
        std::filesystem::exists(packaged) ? packaged : development);
}

void set_service_port_override(std::uint16_t port) {
    const auto value = std::to_string(port);
#ifdef _WIN32
    if (_putenv_s("STREAMFIND_SERVICE_PORT", value.c_str()) != 0)
        throw std::runtime_error("unable to set the selected streamfind service port");
#else
    if (setenv("STREAMFIND_SERVICE_PORT", value.c_str(), 1) != 0)
        throw std::runtime_error("unable to set the selected streamfind service port");
#endif
}

std::vector<Json> wait_for_service(const char *executable, std::uint16_t port) {
    for (int attempt = 0; attempt < 300; ++attempt) {
        try {
            const auto session = Json::parse(request(
                parse_endpoint("http://127.0.0.1:" + std::to_string(port)), "GET", "/session"));
            if (session.value("state", "") == "ready") return services();
        } catch (...) { }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("streamfind-server did not become ready");
}

void print_services(const std::vector<Json> &values, bool json) {
    if (json) {
        Json output = Json::array();
        for (const auto &value : values) output.push_back(value);
        std::cout << output.dump(2) << '\n';
        return;
    }
    if (values.empty()) {
        std::cout << "streamfind service: not running\n";
        return;
    }
    for (const auto &value : values) {
        std::cout << "streamfind service: " << value.value("health", "unknown") << '\n'
                  << "  Instance: " << value.value("service_instance_id", "unknown") << '\n'
                  << "  PID: " << value.value("process_id", std::uint64_t{0}) << '\n'
                  << "  Manager PID: " << value.value("manager_process_id", std::uint64_t{0}) << '\n'
                  << "  Endpoint: " << value.value("endpoint", "unknown") << '\n'
                  << "  State: " << value.value("state", "unknown") << '\n'
                  << "  Active workers: " << value.value("active_workers", std::size_t{0}) << '\n'
                  << "  Active workflows: " << value.value("active_workflows", std::size_t{0}) << '\n';
    }
}

int forward_dev_command(int argc, char **argv) {
    const auto executable = std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path() /
#ifdef _WIN32
        "streamfind-dev.exe";
#else
        "streamfind-dev";
#endif
    if (!std::filesystem::is_regular_file(executable))
        throw std::runtime_error("streamfind-dev was not found beside streamfind: " + executable.string());
#ifdef _WIN32
    auto quote = [](const std::wstring &value) {
        std::wstring result = L"\"";
        std::size_t slashes = 0;
        for (const auto character : value) {
            if (character == L'\\') { ++slashes; continue; }
            if (character == L'"') { result.append(slashes * 2 + 1, L'\\'); result += L'"'; slashes = 0; continue; }
            result.append(slashes, L'\\'); slashes = 0; result += character;
        }
        result.append(slashes * 2, L'\\'); result += L'"';
        return result;
    };
    std::wstring command = quote(executable.wstring());
    for (int index = 2; index < argc; ++index) command += L" " + quote(std::filesystem::path(argv[index]).wstring());
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    auto buffer = std::vector<wchar_t>(command.begin(), command.end()); buffer.push_back(L'\0');
    if (!CreateProcessW(executable.wstring().c_str(), buffer.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, executable.parent_path().wstring().c_str(),
                        &startup, &process))
        throw std::runtime_error("unable to launch streamfind-dev");
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD status = 1; GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess); CloseHandle(process.hThread);
    return static_cast<int>(status);
#else
    std::vector<char *> arguments;
    arguments.push_back(const_cast<char *>(executable.c_str()));
    for (int index = 2; index < argc; ++index) arguments.push_back(argv[index]);
    arguments.push_back(nullptr);
    execv(executable.c_str(), arguments.data());
    throw std::runtime_error("unable to launch streamfind-dev");
#endif
}

void print_command_help(std::ostream &output) {
    output << "Usage: streamfind --help | -h\n"
              "       streamfind <command> --help | -h\n\n"
              "Service lifecycle:\n";
    output << "Usage: streamfind service start [--port <port>] [--json]\n"
              "       streamfind service list|status [--json]\n"
              "       streamfind service stop [--instance <id>]\n"
              "       streamfind service restart [--instance <id>]\n"
              "       streamfind service tray\n"
              "\nCommands from the semantic command registry:\n";
    const auto entries = streamfind::catalogue::entries_json();
    if (!entries) {
        output << "  Semantic catalogue unavailable.\n";
        return;
    }
    for (const auto &entry : *entries) {
        if (entry.value("kind", std::string{}) != "command") continue;
        const auto syntax = entry.value("interface", Json::object())
                                .value("cli_syntax", std::string{});
        if (!syntax.empty()) output << "  " << syntax << '\n';
    }
    output << "\nUse -h or --help after any command or subcommand to show its help.\n";
}

std::vector<std::string> help_route(const std::string &syntax) {
    std::istringstream words(syntax);
    std::string word;
    if (!(words >> word) || word != "streamfind") return {};
    std::vector<std::string> route;
    while (words >> word) {
        if (word.starts_with("--") || word.starts_with('<') ||
            word.starts_with('[') || word.starts_with('(')) break;
        route.push_back(word);
    }
    return route;
}

bool help_route_prefix_matches(const std::vector<std::string> &prefix,
                               const std::vector<std::string> &route) {
    if (prefix.size() > route.size()) return false;
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        const auto &expected = prefix[index];
        const auto &actual = route[index];
        if (expected == actual) continue;
        std::size_t begin = 0;
        bool alternative_matches = false;
        while (begin <= expected.size()) {
            const auto end = expected.find('|', begin);
            const auto alternative = expected.substr(begin,
                end == std::string::npos ? std::string::npos : end - begin);
            if (alternative == actual) alternative_matches = true;
            if (end == std::string::npos) break;
            begin = end + 1;
        }
        if (!alternative_matches) return false;
    }
    return true;
}

void print_service_help(std::ostream &output, const std::vector<std::string> &route) {
    output << "Usage: streamfind service <command> [options]\n\n";
    if (route.size() < 2) {
        output << "  start [--port <port>] [--json]  Start or reuse the tray-managed service\n"
                  "  list [--json]                   List services in this package scope\n"
                  "  status [--instance <id>] [--json] Show service health and details\n"
                  "  stop [--instance <id>]          Stop a service in this package scope\n"
                  "  restart [--instance <id>]       Restart a service\n"
                  "  tray                            Start or show the tray manager\n";
        return;
    }
    const auto &action = route[1];
    if (action == "start")
        output << "Usage: streamfind service start [--port <port>] [--json]\n"
                  "Starts or reuses the service managed by this package's tray lifecycle.\n";
    else if (action == "list|status")
        output << "Usage: streamfind service list [--json]\n"
                  "       streamfind service status [--instance <id>] [--json]\n";
    else if (action == "list" || action == "status")
        output << "Usage: streamfind service " << action
               << (action == "status" ? " [--instance <id>]" : "") << " [--json]\n";
    else if (action == "stop" || action == "restart")
        output << "Usage: streamfind service " << action << " [--instance <id>]\n";
    else if (action == "tray")
        output << "Usage: streamfind service tray\n";
    else
        output << "Unknown service command: " << action << '\n';
}

bool print_help_for_arguments(std::ostream &output, int argc, char **argv) {
    std::vector<std::string> requested;
    int begin = 1;
    if (argc > 1 && std::string(argv[1]) == "help") begin = 2;
    for (int index = begin; index < argc; ++index) {
        const std::string token(argv[index]);
        if (token == "-h" || token == "--help" || token == "help") break;
        if (token.starts_with('-')) break;
        requested.push_back(token);
    }
    if (!requested.empty() && requested.front() == "service") {
        print_service_help(output, requested);
        return true;
    }

    const auto entries = streamfind::catalogue::entries_json();
    if (!entries) {
        print_command_help(output);
        return true;
    }
    struct Candidate {
        const Json *entry;
        std::vector<std::string> route;
    };
    std::vector<Candidate> candidates;
    for (const auto &entry : *entries) {
        if (entry.value("kind", std::string{}) != "command") continue;
        const auto syntax = entry.value("interface", Json::object())
                                .value("cli_syntax", std::string{});
        if (syntax.empty()) continue;
        auto route = help_route(syntax);
        if (!route.empty()) candidates.push_back({&entry, std::move(route)});
    }
    if (requested.empty()) {
        print_command_help(output);
        return true;
    }
    const Candidate *exact = nullptr;
    for (const auto &candidate : candidates) {
        if (!help_route_prefix_matches(candidate.route, requested)) continue;
        if (exact == nullptr || candidate.route.size() > exact->route.size())
            exact = &candidate;
    }
    if (exact != nullptr) {
        const auto syntax = exact->entry->at("interface").value("cli_syntax", std::string{});
        output << exact->entry->value("label", "streamfind command") << "\n\n"
               << "Usage: " << syntax << "\n\n"
               << exact->entry->value("definition", "") << '\n';
        const auto guidance = exact->entry->at("interface").value("guidance", std::string{});
        if (!guidance.empty()) output << '\n' << guidance << '\n';
        return true;
    }

    std::vector<const Candidate *> matching;
    for (const auto &candidate : candidates) {
        if (help_route_prefix_matches(requested, candidate.route))
            matching.push_back(&candidate);
    }
    if (matching.empty()) {
        output << "No command help found for: streamfind";
        for (const auto &token : requested) output << ' ' << token;
        output << "\n\n";
        print_command_help(output);
        return true;
    }
    output << "Commands under: streamfind";
    for (const auto &token : requested) output << ' ' << token;
    output << "\n\n";
    for (const auto *candidate : matching) {
        output << "  " << candidate->entry->value("interface", Json::object())
                                .value("cli_syntax", std::string{}) << '\n'
               << "    " << candidate->entry->value("label", "") << ": "
               << candidate->entry->value("definition", "") << '\n';
    }
    return true;
}

}  // namespace streamfind::service_cli::detail

int main(int argc, char **argv) {
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
#endif
    const auto finish = [](int code) {
#ifdef _WIN32
        WSACleanup();
#endif
        return code;
    };
    try {
        bool help_requested = argc >= 2 && std::string(argv[1]) == "help";
        for (int index = 1; index < argc; ++index) {
            const std::string token(argv[index]);
            if (token == "-h" || token == "--help") {
                help_requested = true;
                break;
            }
        }
        if (help_requested) {
            streamfind::service::ServiceDiscovery::configure_runtime_scope();
            streamfind::service_cli::detail::print_help_for_arguments(std::cout, argc, argv);
            return finish(0);
        }
        if (argc >= 2 && std::string(argv[1]) == "dev")
            return finish(streamfind::service_cli::detail::forward_dev_command(argc, argv));
        streamfind::service::ServiceDiscovery::configure_runtime_scope();
        if (argc >= 2 && std::string(argv[1]) == "catalogue") {
            if (argc < 3)
                throw std::runtime_error("Usage: streamfind catalogue plugins|modules|operations|operation [options]");
            const std::string action(argv[2]);
            const auto command = streamfind::api::command_from_cli_route("catalogue " + action);
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for catalogue option: " + option);
                const std::string value(argv[++index]);
                if (option == "--plugin") arguments["plugin"] = value;
                else if (option == "--module") arguments["module"] = value;
                else if (option == "--search") arguments["search"] = value;
                else if (option == "--operation") arguments["operation"] = value;
                else throw std::runtime_error("unknown catalogue option: " + option);
            }
            if (command == streamfind::api::ProjectCommand::get_modules && !arguments.contains("plugin"))
                throw std::runtime_error("catalogue modules requires --plugin");
            if (command == streamfind::api::ProjectCommand::get_operations &&
                (!arguments.contains("plugin") || arguments.at("plugin").get<std::string>().empty()))
                throw std::runtime_error("catalogue operations requires --plugin");
            if (command == streamfind::api::ProjectCommand::get_operation && !arguments.contains("operation"))
                throw std::runtime_error("catalogue operation requires --operation");
            if (command == streamfind::api::ProjectCommand::get_plugins && !arguments.empty())
                throw std::runtime_error("catalogue plugins does not accept filters");
            if (command == streamfind::api::ProjectCommand::get_modules &&
                (arguments.size() != 1 || !arguments.contains("plugin")))
                throw std::runtime_error("catalogue modules accepts only --plugin");
            if (command == streamfind::api::ProjectCommand::get_operations &&
                (arguments.size() > 3 || arguments.contains("operation")))
                throw std::runtime_error("catalogue operations accepts --plugin, --module, and --search");
            if (command == streamfind::api::ProjectCommand::get_operation &&
                (arguments.size() != 1 || !arguments.contains("operation")))
                throw std::runtime_error("catalogue operation accepts only --operation");
            streamfind::OperationRegistry operation_registry;
            std::cout << streamfind::api::run(
                command, arguments,
                operation_registry).dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 2 && std::string(argv[1]) == "project") {
            if (argc < 3)
                throw std::runtime_error("Usage: streamfind project create|open|describe|validate|plugins|copy|close|audit --project-path <path> [options]");
            const std::string action(argv[2]);
            const auto command = action == "open"
                ? streamfind::api::command_from_string("describe")
                : streamfind::api::command_from_cli_route("project " + action);
            std::filesystem::path project_path;
            std::filesystem::path destination_path;
            std::filesystem::path workflow_metadata_path;
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for project option: " + option);
                const std::filesystem::path value(argv[++index]);
                if (option == "--project-path") project_path = value;
                else if (action == "copy" && option == "--destination-project-path") destination_path = value;
                else if (action == "create" && option == "--workflow-metadata-file") workflow_metadata_path = value;
                else throw std::runtime_error("unknown project option for " + action + ": " + option);
            }
            if (project_path.empty())
                throw std::runtime_error("project command requires --project-path");
            streamfind::OperationRegistry operation_registry;
            auto request = streamfind::Json{{"project_path", project_path.string()}};
            if (command == streamfind::api::ProjectCommand::copy) {
                if (destination_path.empty())
                    throw std::runtime_error("project copy requires --destination-project-path");
                request["destination_project_path"] = destination_path.string();
            }
            if (command == streamfind::api::ProjectCommand::create && !workflow_metadata_path.empty()) {
                std::ifstream input(workflow_metadata_path, std::ios::binary);
                if (!input) throw std::runtime_error("could not open workflow metadata file: " + workflow_metadata_path.string());
                request["workflow_metadata"] = streamfind::Json::parse(input);
                if (!request["workflow_metadata"].is_object())
                    throw std::runtime_error("workflow metadata file must contain a JSON object");
            }
            const auto result = streamfind::api::run(
                command, request, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 3 && std::string(argv[1]) == "operation" &&
            std::string(argv[2]) == "run") {
            streamfind::Json arguments = streamfind::Json::object();
            std::filesystem::path arguments_path;
            std::filesystem::path inputs_path;
            std::filesystem::path scope_path;
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for operation option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--operation") arguments["operation"] = value;
                else if (option == "--arguments-file") arguments_path = value;
                else if (option == "--inputs-file") inputs_path = value;
                else if (option == "--scope-file") scope_path = value;
                else if (option == "--operation-instance") {
                    std::size_t consumed = 0;
                    const auto instance = std::stoll(value, &consumed);
                    if (consumed != value.size())
                        throw std::runtime_error("--operation-instance must be an integer");
                    arguments["operation_instance"] = instance;
                } else throw std::runtime_error("unknown operation option: " + option);
            }
            if (!arguments.contains("project_path") || !arguments.contains("operation"))
                throw std::runtime_error("operation run requires --project-path and --operation");
            const auto read_object = [](const std::filesystem::path &path, const char *name) {
                std::ifstream input(path, std::ios::binary);
                if (!input) throw std::runtime_error(std::string("could not open ") + name + " file: " + path.string());
                auto value = streamfind::Json::parse(input);
                if (!value.is_object()) throw std::runtime_error(std::string(name) + " file must contain a JSON object");
                return value;
            };
            if (!arguments_path.empty()) arguments["arguments"] = read_object(arguments_path, "operation arguments");
            else arguments["arguments"] = streamfind::Json::object();
            if (!inputs_path.empty()) arguments["inputs"] = read_object(inputs_path, "operation inputs");
            if (!scope_path.empty()) arguments["scope"] = read_object(scope_path, "operation scope");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("operation run"), arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "operation" && std::string(argv[3]) == "inputs") {
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow operation input option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--operation-id") {
                    std::size_t consumed = 0;
                    const auto id = std::stoll(value, &consumed);
                    if (consumed != value.size())
                        throw std::runtime_error("--operation-id must be an integer");
                    arguments["operation_id"] = id;
                } else throw std::runtime_error("unknown workflow operation input option: " + option);
            }
            if (!arguments.contains("project_path") || !arguments.contains("operation_id"))
                throw std::runtime_error("workflow operation inputs requires --project-path and --operation-id");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("workflow operation inputs"),
                arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "operation" && std::string(argv[3]) == "add") {
            std::filesystem::path project_path;
            std::filesystem::path parameters_path;
            std::filesystem::path inputs_path;
            std::filesystem::path position_path;
            std::string operation;
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow operation option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") project_path = value;
                else if (option == "--operation") operation = value;
                else if (option == "--parameters-file") parameters_path = value;
                else if (option == "--inputs-file") inputs_path = value;
                else if (option == "--position-file") position_path = value;
                else throw std::runtime_error("unknown workflow operation option: " + option);
            }
            if (project_path.empty() || operation.empty())
                throw std::runtime_error("workflow operation add requires --project-path and --operation");
            streamfind::Json arguments{{"project_path", project_path.string()},
                                       {"operation", operation}};
            const auto read_object = [](const std::filesystem::path &path, const char *name) {
                if (path.empty()) return streamfind::Json::object();
                std::ifstream input(path, std::ios::binary);
                if (!input) throw std::runtime_error(std::string("could not open ") + name + " file: " + path.string());
                auto value = streamfind::Json::parse(input);
                if (!value.is_object()) throw std::runtime_error(std::string(name) + " file must contain a JSON object");
                return value;
            };
            arguments["parameters"] = read_object(parameters_path, "parameters");
            arguments["inputs"] = read_object(inputs_path, "inputs");
            arguments["position"] = read_object(position_path, "position");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("workflow operation add"),
                arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "operation" && std::string(argv[3]) == "update") {
            streamfind::Json arguments = streamfind::Json::object();
            std::filesystem::path patch_path;
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc) throw std::runtime_error("missing value for workflow operation update option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--operation-id") arguments["operation_id"] = std::stoll(value);
                else if (option == "--patch-file") patch_path = value;
                else throw std::runtime_error("unknown workflow operation update option: " + option);
            }
            if (!arguments.contains("project_path") || !arguments.contains("operation_id") || patch_path.empty())
                throw std::runtime_error("workflow operation update requires --project-path, --operation-id, and --patch-file");
            std::ifstream input(patch_path, std::ios::binary);
            if (!input) throw std::runtime_error("could not open workflow operation patch file: " + patch_path.string());
            arguments["patch"] = streamfind::Json::parse(input);
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(streamfind::api::command_from_cli_route("workflow operation update"), arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "operation" && std::string(argv[3]) == "remove") {
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc) throw std::runtime_error("missing value for workflow operation remove option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--operation-id") arguments["operation_id"] = std::stoll(value);
                else throw std::runtime_error("unknown workflow operation remove option: " + option);
            }
            if (!arguments.contains("project_path") || !arguments.contains("operation_id"))
                throw std::runtime_error("workflow operation remove requires --project-path and --operation-id");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(streamfind::api::command_from_cli_route("workflow operation remove"), arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "connection" && std::string(argv[3]) == "add") {
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow connection option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--source-operation" || option == "--target-operation") {
                    std::size_t consumed = 0;
                    const auto id = std::stoll(value, &consumed);
                    if (consumed != value.size()) throw std::runtime_error(option + " must be an integer");
                    arguments[option == "--source-operation" ? "source_operation" : "target_operation"] = id;
                } else if (option == "--source-port") arguments["source_port"] = value;
                else if (option == "--target-port") arguments["target_port"] = value;
                else throw std::runtime_error("unknown workflow connection option: " + option);
            }
            for (const auto *field : {"project_path", "source_operation", "source_port",
                                      "target_operation", "target_port"})
                if (!arguments.contains(field))
                    throw std::runtime_error(std::string("workflow connection add requires ") + field);
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("workflow connection add"),
                arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "connection" && (std::string(argv[3]) == "update" || std::string(argv[3]) == "remove")) {
            const std::string action(argv[3]);
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc) throw std::runtime_error("missing value for workflow connection option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--connection-index") arguments["connection_index"] = std::stoll(value);
                else if (option == "--definition-revision") arguments["definition_revision"] = std::stoll(value);
                else if (option == "--source-operation" || option == "--target-operation")
                    arguments[option == "--source-operation" ? "source_operation" : "target_operation"] = std::stoll(value);
                else if (option == "--source-port") arguments["source_port"] = value;
                else if (option == "--target-port") arguments["target_port"] = value;
                else throw std::runtime_error("unknown workflow connection option: " + option);
            }
            if (!arguments.contains("project_path") || !arguments.contains("connection_index") || !arguments.contains("definition_revision"))
                throw std::runtime_error("workflow connection " + action + " requires --project-path, --connection-index and --definition-revision");
            if (action == "update")
                for (const auto *key : {"source_operation", "source_port", "target_operation", "target_port"})
                    if (!arguments.contains(key)) throw std::runtime_error(std::string("workflow connection update requires ") + key);
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(streamfind::api::command_from_cli_route("workflow connection " + action), arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "execution") {
            const std::string action(argv[3]);
            const auto command = streamfind::api::command_from_cli_route(
                "workflow execution " + action);
            streamfind::Json arguments = streamfind::Json::object();
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow execution option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (option == "--operation-instance") {
                    std::size_t consumed = 0;
                    const auto instance = std::stoll(value, &consumed);
                    if (consumed != value.size())
                        throw std::runtime_error("--operation-instance must be an integer");
                    arguments["operation_instance"] = instance;
                } else if (option == "--status") arguments["status"] = value;
                else if (option == "--execution-mode") arguments["execution_mode"] = value;
                else throw std::runtime_error("unknown workflow execution option: " + option);
            }
            if (!arguments.contains("project_path"))
                throw std::runtime_error("workflow execution command requires --project-path");
            if (action == "transition" && !arguments.contains("status"))
                throw std::runtime_error("workflow execution transition requires --status");
            if (action != "transition" && arguments.contains("status"))
                throw std::runtime_error("--status is only valid for workflow execution transition");
            if (action != "transition" && arguments.contains("execution_mode"))
                throw std::runtime_error("--execution-mode is only valid for workflow execution transition");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                command, arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 3 && std::string(argv[1]) == "result") {
            const std::string action(argv[2]);
            if (action == "help" || action == "--help") {
                std::cout << "Usage: streamfind result list|current --project-path <path>\n"
                             "       streamfind result get --project-path <path> [selectors] [--include-data options]\n"
                             "Selectors: --result-id ID | --operation ID | --operation-instance ID |\n"
                             "           --output-port ID | --workflow-revision N\n"
                             "Data: --include-data [--columns-file JSON-array] [--filters-file JSON-array]\n"
                             "      [--limit 1..10000] [--offset N]\n"
                             "Table data requires a unique selector and a non-empty columns array.\n";
                return finish(0);
            }
            const auto command = streamfind::api::command_from_cli_route("result " + action);
            streamfind::Json arguments = streamfind::Json::object();
            std::filesystem::path columns_path;
            std::filesystem::path filters_path;
            const auto parse_integer = [](const std::string &value, const std::string &option) {
                std::size_t consumed = 0;
                const auto parsed = std::stoll(value, &consumed);
                if (consumed != value.size())
                    throw std::runtime_error(option + " must be an integer");
                return parsed;
            };
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (action == "get" && option == "--include-data") {
                    arguments["include_data"] = true;
                    continue;
                }
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for result option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (action == "get" && option == "--result-id") arguments["result_id"] = value;
                else if (action == "get" && option == "--operation") arguments["operation"] = value;
                else if (action == "get" && option == "--operation-instance")
                    arguments["operation_instance"] = parse_integer(value, option);
                else if (action == "get" && option == "--output-port") arguments["output_port"] = value;
                else if (action == "get" && option == "--workflow-revision")
                    arguments["workflow_revision"] = parse_integer(value, option);
                else if (action == "get" && option == "--columns-file") columns_path = value;
                else if (action == "get" && option == "--filters-file") filters_path = value;
                else if (action == "get" && option == "--limit")
                    arguments["limit"] = parse_integer(value, option);
                else if (action == "get" && option == "--offset")
                    arguments["offset"] = parse_integer(value, option);
                else throw std::runtime_error("unknown result option: " + option);
            }
            if (!arguments.contains("project_path"))
                throw std::runtime_error("result command requires --project-path");
            if (action != "get" && arguments.size() != 1)
                throw std::runtime_error("result list/current accept only --project-path");
            const auto read_json_array = [](const std::filesystem::path &path, const char *name) {
                std::ifstream input(path, std::ios::binary);
                if (!input) throw std::runtime_error(std::string("could not open ") + name + " file: " + path.string());
                auto value = streamfind::Json::parse(input);
                if (!value.is_array()) throw std::runtime_error(std::string(name) + " file must contain a JSON array");
                return value;
            };
            if (!columns_path.empty()) arguments["columns"] = read_json_array(columns_path, "columns");
            if (!filters_path.empty()) arguments["filters"] = read_json_array(filters_path, "filters");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                command, arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 4 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "metadata") {
            const std::string action(argv[3]);
            if (action != "get" && action != "set")
                throw std::runtime_error("workflow metadata action must be get or set");
            streamfind::Json arguments = streamfind::Json::object();
            std::filesystem::path metadata_path;
            for (int index = 4; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow metadata option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") arguments["project_path"] = value;
                else if (action == "set" && option == "--metadata-file") metadata_path = value;
                else if (action == "set" && option == "--revision") {
                    std::size_t consumed = 0;
                    const auto revision = std::stoll(value, &consumed);
                    if (consumed != value.size()) throw std::runtime_error("--revision must be an integer");
                    arguments["definition_revision"] = revision;
                } else throw std::runtime_error("unknown workflow metadata option: " + option);
            }
            if (!arguments.contains("project_path"))
                throw std::runtime_error("workflow metadata requires --project-path");
            if (action == "get" && arguments.size() != 1)
                throw std::runtime_error("workflow metadata get accepts only --project-path");
            if (action == "set") {
                if (metadata_path.empty() || !arguments.contains("definition_revision"))
                    throw std::runtime_error("workflow metadata set requires --metadata-file and --revision from workflow get");
                std::ifstream input(metadata_path, std::ios::binary);
                if (!input) throw std::runtime_error("could not open workflow metadata file: " + metadata_path.string());
                arguments["workflow_metadata"] = streamfind::Json::parse(input);
                if (!arguments["workflow_metadata"].is_object())
                    throw std::runtime_error("workflow metadata file must contain a JSON object");
            }
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("workflow metadata " + action),
                arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 3 && std::string(argv[1]) == "workflow" &&
            std::string(argv[2]) == "demos") {
            if (argc != 3)
                throw std::runtime_error("workflow demos does not accept options");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("workflow demos"),
                streamfind::Json::object(), operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 2 && std::string(argv[1]) == "workflow") {
            if (argc < 3)
                throw std::runtime_error("Usage: streamfind workflow get|validate|set|run --project-path <path> [options]");
            const std::string action(argv[2]);
            const auto command = streamfind::api::command_from_cli_route("workflow " + action);
            std::filesystem::path project_path;
            std::filesystem::path workflow_path;
            std::string execution_mode = "detailed";
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (index + 1 >= argc)
                    throw std::runtime_error("missing value for workflow option: " + option);
                const std::string value(argv[++index]);
                if (option == "--project-path") project_path = value;
                else if (option == "--workflow-file") workflow_path = value;
                else if (option == "--execution-mode") execution_mode = value;
                else throw std::runtime_error("unknown workflow option: " + option);
            }
            if (project_path.empty())
                throw std::runtime_error("workflow command requires --project-path");
            if ((action == "set" || (action == "validate" && !workflow_path.empty())) &&
                workflow_path.empty())
                throw std::runtime_error("workflow set requires --workflow-file");
            if (action != "run" && execution_mode != "detailed")
                throw std::runtime_error("--execution-mode is only valid for workflow run");
            streamfind::Json arguments{{"project_path", project_path.string()}};
            if (action == "run") arguments["execution_mode"] = execution_mode;
            if (!workflow_path.empty()) {
                std::ifstream input(workflow_path, std::ios::binary);
                if (!input)
                    throw std::runtime_error("could not open workflow file: " + workflow_path.string());
                arguments["workflow"] = streamfind::Json::parse(input);
            }
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                command, arguments, operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 3 && std::string(argv[1]) == "dependency") {
            const std::string action(argv[2]);
            if (action == "list") {
                if (argc != 3)
                    throw std::runtime_error("dependency list does not accept options");
                streamfind::OperationRegistry operation_registry;
                const auto result = streamfind::api::run(
                    streamfind::api::command_from_cli_route("dependency list"),
                    streamfind::Json::object(), operation_registry);
                std::cout << result.dump(2) << '\n';
                return finish(0);
            }
            if (action != "install")
                throw std::runtime_error("unknown dependency action: " + action);
            std::filesystem::path dependency_ids_path;
            bool allow_network = false;
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if (option == "--allow-network") {
                    allow_network = true;
                    continue;
                }
                if (option == "--dependency-ids-file" && index + 1 < argc) {
                    dependency_ids_path = argv[++index];
                    continue;
                }
                throw std::runtime_error("unknown or incomplete dependency install option: " + option);
            }
            if (dependency_ids_path.empty())
                throw std::runtime_error("dependency install requires --dependency-ids-file");
            if (!allow_network)
                throw std::runtime_error("dependency install requires explicit --allow-network consent");
            std::ifstream input(dependency_ids_path, std::ios::binary);
            if (!input)
                throw std::runtime_error("could not open dependency IDs file: " + dependency_ids_path.string());
            auto dependency_ids = streamfind::Json::parse(input);
            if (!dependency_ids.is_array() || dependency_ids.empty() ||
                !std::all_of(dependency_ids.begin(), dependency_ids.end(),
                    [](const auto &value) { return value.is_string() && !value.template get<std::string>().empty(); }))
                throw std::runtime_error("dependency IDs file must contain a nonempty array of strings");
            streamfind::OperationRegistry operation_registry;
            const auto result = streamfind::api::run(
                streamfind::api::command_from_cli_route("dependency install"),
                streamfind::Json{{"dependency_ids", dependency_ids}, {"allow_network", true}},
                operation_registry);
            std::cout << result.dump(2) << '\n';
            return finish(0);
        }
        if (argc >= 2 && std::string(argv[1]) == "scheduler") {
            if (argc < 3) throw std::runtime_error(
                "Usage: streamfind scheduler get --project-path <path>\n"
                "       streamfind scheduler status --project-path <path> [--history-limit <n>] [--history-offset <n>]\n"
                "       streamfind scheduler set --project-path <path> --settings-file <json> --revision <n>\n"
                "Use scheduler get first. The settings file contains the complete scheduler_settings object; "
                "required fields are enabled, execution_mode, and trigger; retry_policy is optional.");
            const std::string action(argv[2]);
            if (action != "get" && action != "status" && action != "set" &&
                action != "--help" && action != "-h") {
                throw std::runtime_error("unknown scheduler action: " + action +
                                         " (expected get, status, or set)");
            }
            if (action == "--help" || action == "-h" ||
                (action == "set" && argc >= 4 &&
                 (std::string(argv[3]) == "--help" || std::string(argv[3]) == "-h"))) {
                std::cout << "Usage: streamfind scheduler get --project-path <path>\n"
                             "       streamfind scheduler status --project-path <path> [--history-limit <n>] [--history-offset <n>]\n"
                             "       streamfind scheduler set --project-path <path> --settings-file <json> --revision <n>\n\n"
                             "scheduler get returns {scheduler_settings, configuration_revision}. Pass the revision unchanged to set.\n"
                             "scheduler status returns runtime state, recent occurrences, and paginated run history (newest first).\n"
                             "history_limit defaults to 100 and must be 1..1000; history_offset defaults to 0.\n"
                             "The settings file must contain scheduler_settings only, for example:\n"
                             "{\"enabled\":true,\"execution_mode\":\"detailed\",\"trigger\":{\"type\":\"interval\",\"seconds\":300},\"retry_policy\":{\"max_retries\":3,\"retry_delay_seconds\":30}}\n"
                             "Triggers: interval requires seconds >= 1; after_completion requires delay_seconds >= 0.\n"
                             "retry_policy is optional and applies to failed scheduled runs for either trigger.\n";
                return finish(0);
            }
            std::filesystem::path project_path;
            std::filesystem::path settings_path;
            std::int64_t revision = 0;
            std::size_t history_limit = 100;
            std::size_t history_offset = 0;
            const auto parse_integer = [](const std::string &value, auto &result,
                                          const std::string &option) {
                using Value = std::remove_reference_t<decltype(result)>;
                if (value.empty() || value.front() == '-')
                    throw std::runtime_error(option + " must be a nonnegative integer");
                Value parsed{};
                const auto conversion = std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (conversion.ec != std::errc{} || conversion.ptr != value.data() + value.size())
                    throw std::runtime_error(option + " must be a valid integer");
                result = parsed;
            };
            for (int index = 3; index < argc; ++index) {
                const std::string option(argv[index]);
                if ((option == "--project-path" || option == "--settings-file" || option == "--revision" ||
                     option == "--history-limit" || option == "--history-offset") &&
                    index + 1 < argc) {
                    const std::string value(argv[++index]);
                    if (option == "--project-path") project_path = value;
                    else if (option == "--settings-file") settings_path = value;
                    else if (option == "--revision") parse_integer(value, revision, option);
                    else if (option == "--history-limit") parse_integer(value, history_limit, option);
                    else parse_integer(value, history_offset, option);
                } else {
                    throw std::runtime_error("unknown or incomplete scheduler option: " + option);
                }
            }
            if (project_path.empty()) throw std::runtime_error("scheduler command requires --project-path");
            if (action == "get" && (!settings_path.empty() || revision != 0 ||
                                    history_limit != 100 || history_offset != 0))
                throw std::runtime_error("scheduler get accepts only --project-path");
            if (action == "status" && (!settings_path.empty() || revision != 0))
                throw std::runtime_error("scheduler status accepts only --project-path, --history-limit, and --history-offset");
            if (action == "set" && (history_limit != 100 || history_offset != 0))
                throw std::runtime_error("scheduler set does not accept history options");
            if (action == "set") {
                if (settings_path.empty() || revision < 1)
                    throw std::runtime_error("scheduler set requires --settings-file and --revision from scheduler get");
            }
            streamfind::Json scheduler_settings;
            if (action == "set") {
                std::ifstream input(settings_path);
                if (!input) throw std::runtime_error("could not open scheduler settings file: " + settings_path.string());
                scheduler_settings = streamfind::Json::parse(input);
                if (!scheduler_settings.is_object())
                    throw std::runtime_error("scheduler settings file must contain the complete scheduler_settings JSON object, not a CLI response envelope");
            }
            streamfind::Json arguments{{"project_path", project_path.string()}};
            streamfind::OperationRegistry operation_registry;
            if (action == "status") {
                arguments["history_limit"] = history_limit;
                arguments["history_offset"] = history_offset;
                std::cout << streamfind::api::run(
                    streamfind::api::command_from_cli_route("scheduler status"),
                    arguments, operation_registry).dump(2) << '\n';
                return finish(0);
            }
            if (action == "get") {
                std::cout << streamfind::api::run(
                    streamfind::api::command_from_cli_route("scheduler get"),
                    arguments, operation_registry).dump(2) << '\n';
                return finish(0);
            }
            if (action == "set") {
                arguments["scheduler_settings"] = scheduler_settings;
                arguments["configuration_revision"] = revision;
                std::cout << streamfind::api::run(
                    streamfind::api::command_from_cli_route("scheduler set"),
                    arguments, operation_registry).dump(2) << '\n';
                return finish(0);
            }
            throw std::runtime_error("unsupported scheduler action: " + action);
        }
        if (argc < 3 || std::string(argv[1]) != "service") {
            streamfind::service_cli::detail::print_command_help(std::cout);
            const bool help_requested = argc >= 2 &&
                (std::string(argv[1]) == "--help" || std::string(argv[1]) == "help");
            return finish(argc < 2 || help_requested ? 0 : 2);
        }
        const std::string command = argv[2];
        bool json = false;
        std::string instance;
        const auto configuration = streamfind::service_cli::detail::configured_service_configuration(argv[0]);
        std::uint16_t port = configuration.port;
        bool explicit_port = false;
        for (int index = 3; index < argc; ++index) {
            if (std::string(argv[index]) == "--json") json = true;
            else if (std::string(argv[index]) == "--instance" && index + 1 < argc) instance = argv[++index];
            else if (std::string(argv[index]) == "--port" && index + 1 < argc) {
                const std::string value(argv[++index]);
                std::size_t consumed = 0;
                const auto parsed = std::stoul(value, &consumed);
                if (consumed != value.size())
                    throw std::runtime_error("service start has an invalid port");
                if (parsed > 65535 || parsed == 0) throw std::runtime_error("service start has an invalid port");
                port = static_cast<std::uint16_t>(parsed);
                explicit_port = true;
            }
            else throw std::runtime_error("unknown service option");
        }
        if (explicit_port && command != "start")
            throw std::runtime_error("--port is only valid for service start");
        const auto values = streamfind::service_cli::detail::services();
        if (command == "start") {
            for (const auto &value : values) {
                if (value.value("health", "") == "healthy") {
                    if (value.value("manager_process_id", std::uint64_t{0}) != 0) {
                        const auto running_port = streamfind::service_cli::detail::parse_endpoint(
                            value.value("endpoint", "")).port;
                        if (explicit_port && running_port != port)
                            throw std::runtime_error("a streamfind service is already running on another endpoint");
                        streamfind::service_cli::detail::print_services(values, json);
                        return finish(0);
                    }
                    streamfind::service::stop_service(value.value("service_instance_id", std::string{}));
                    for (int attempt = 0; attempt < 100 &&
                         !streamfind::service::ServiceDiscovery::record_paths().empty(); ++attempt)
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    break;
                }
            }
            if (!explicit_port && configuration.automatic_port_fallback) {
                const auto selected = streamfind::select_service_port(port);
                if (selected != port)
                    std::cout << "Configured service port " << port << " is busy; using "
                              << selected << ".\n";
                port = selected;
            } else if (!explicit_port) {
                try {
                    (void)streamfind::select_service_port(port, 1);
                } catch (...) {
                    throw std::runtime_error("configured streamfind service port is busy and automatic fallback is disabled");
                }
            } else {
                try {
                    (void)streamfind::select_service_port(port, 1);
                } catch (...) {
                    throw std::runtime_error("requested streamfind service port " + std::to_string(port) +
                                             " is busy; choose another port with --port");
                }
            }
            streamfind::service_cli::detail::set_service_port_override(port);
            streamfind::service_cli::detail::start_tray_process(argv[0]);
            const auto ready = streamfind::service_cli::detail::wait_for_service(argv[0], port);
            streamfind::service_cli::detail::print_services(ready, json);
            return finish(0);
        }
        if (command == "list" || command == "status") {
            if (command == "status" && !instance.empty()) {
                std::vector<streamfind::Json> selected;
                for (const auto &value : values)
                    if (value.value("service_instance_id", "") == instance) selected.push_back(value);
                streamfind::service_cli::detail::print_services(selected, json);
                return finish(selected.empty() ? 1 : 0);
            }
            streamfind::service_cli::detail::print_services(values, json);
            return finish(0);
        }
        if (command == "stop") {
            const auto paths = streamfind::service::ServiceDiscovery::record_paths();
            if (instance.empty()) {
                std::vector<streamfind::Json> healthy;
                for (const auto &value : values)
                    if (value.value("health", "") == "healthy") healthy.push_back(value);
                if (healthy.empty()) throw std::runtime_error("no healthy streamfind service is running");
                if (healthy.size() > 1)
                    throw std::runtime_error("multiple streamfind services are running; use --instance <id>");
                instance = healthy.front().value("service_instance_id", "");
            }
            for (const auto &path : paths) {
                const auto record = streamfind::service::ServiceDiscovery::read(path);
                if (record.service_instance_id != instance) continue;
                const auto matching = std::find_if(values.begin(), values.end(), [&](const auto &value) {
                    return value.value("service_instance_id", "") == instance &&
                           value.value("health", "") == "healthy";
                });
                if (matching == values.end())
                    throw std::runtime_error("service instance is not healthy or its discovery token is stale");
                const auto response = streamfind::service_cli::detail::request(
                    streamfind::service_cli::detail::parse_endpoint(record.endpoint), "POST", "/service/stop",
                    {"X-streamfind-Token: " + record.token});
                const auto manager_process_id = record.manager_process_id;
                bool stopped = false;
                for (int attempt = 0; attempt < 200; ++attempt) {
                    const auto current_paths = streamfind::service::ServiceDiscovery::record_paths();
                    const auto still_running = std::any_of(current_paths.begin(), current_paths.end(),
                        [&](const auto &current_path) {
                            try {
                                return streamfind::service::ServiceDiscovery::read(current_path)
                                           .service_instance_id == instance;
                            } catch (...) { return false; }
                        });
                    if (!still_running) { stopped = true; break; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (!stopped)
                    throw std::runtime_error("streamfind service did not stop within 20 seconds");
                for (int attempt = 0; manager_process_id != 0 && attempt < 50; ++attempt) {
                    if (!streamfind::service_cli::detail::process_is_running(manager_process_id)) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (manager_process_id != 0 &&
                    streamfind::service_cli::detail::process_is_running(manager_process_id))
                    throw std::runtime_error("streamfind tray manager did not exit after service shutdown");
                std::cout << response << '\n';
                return finish(0);
            }
            throw std::runtime_error("service instance not found");
        }
        if (command == "restart") {
            if (instance.empty()) {
                if (values.size() != 1) throw std::runtime_error(values.empty()
                    ? "no streamfind service is running"
                    : "multiple streamfind services are running; use --instance <id>");
                instance = values.front().value("service_instance_id", "");
            }
            std::uint64_t manager_process_id = 0;
            bool found = false;
            for (const auto &value : values) {
                if (value.value("service_instance_id", "") != instance) continue;
                port = streamfind::service_cli::detail::parse_endpoint(
                    value.value("endpoint", "")).port;
                manager_process_id = value.value("manager_process_id", std::uint64_t{0});
                found = true;
                break;
            }
            if (!found) throw std::runtime_error("service instance not found");
            streamfind::service_cli::detail::set_service_port_override(port);
            streamfind::service::stop_service(instance);
            bool stopped = false;
            for (int attempt = 0; attempt < 200; ++attempt) {
                const auto current_paths = streamfind::service::ServiceDiscovery::record_paths();
                const auto still_registered = std::any_of(current_paths.begin(), current_paths.end(),
                    [&](const auto &path) {
                        try {
                            return streamfind::service::ServiceDiscovery::read(path).service_instance_id == instance;
                        } catch (...) { return false; }
                    });
                if (!still_registered) { stopped = true; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!stopped) throw std::runtime_error("streamfind service did not stop within 20 seconds");
            for (int attempt = 0; manager_process_id != 0 && attempt < 100; ++attempt) {
                if (!streamfind::service_cli::detail::process_is_running(manager_process_id)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (manager_process_id != 0 &&
                streamfind::service_cli::detail::process_is_running(manager_process_id))
                throw std::runtime_error("streamfind tray manager did not exit after service shutdown");
            streamfind::service_cli::detail::start_tray_process(argv[0]);
            const auto ready = streamfind::service_cli::detail::wait_for_service(argv[0], port);
            streamfind::service_cli::detail::print_services(ready, json);
            return finish(0);
        }
        if (command == "tray") {
            if (!instance.empty()) throw std::runtime_error("service tray does not accept --instance");
            bool attached_to_running_service = false;
            for (const auto &value : values) {
                if (value.value("health", "") != "healthy") continue;
                port = streamfind::service_cli::detail::parse_endpoint(
                    value.value("endpoint", "")).port;
                attached_to_running_service = true;
                break;
            }
            if (!attached_to_running_service && configuration.automatic_port_fallback)
                port = streamfind::select_service_port(port);
            streamfind::service_cli::detail::set_service_port_override(port);
            streamfind::service_cli::detail::start_tray_process(argv[0]);
            const auto ready = streamfind::service_cli::detail::wait_for_service(argv[0], port);
            streamfind::service_cli::detail::print_services(ready, json);
            std::cout << "streamfind tray manager started.\n";
            return finish(0);
        }
        throw std::runtime_error("unknown service command: " + command);
    } catch (const std::exception &error) {
        std::cerr << "streamfind service: " << error.what() << '\n';
        if (const auto *service_error =
                dynamic_cast<const streamfind::service::ServiceHttpError *>(&error)) {
            auto details = service_error->response_body();
            if (!details.is_object()) details = streamfind::Json::object();
            details["http_status"] = service_error->status_code();
            std::cerr << details.dump() << '\n';
        }
        return finish(1);
    }
}
