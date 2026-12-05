#include "streamfind/sdk/semantic_validator.hpp"

#include <cstdlib>
#include <cerrno>
#include <filesystem>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <spawn.h>
#include <unistd.h>
#include <sys/wait.h>
extern char **environ;
#endif

namespace streamfind::sdk::detail {

struct ProcessResult {
    int exit_code{-1};
    std::string output;
};

std::optional<std::filesystem::path> find_java() {
    const auto executable_name =
#ifdef _WIN32
        std::string("java.exe");
#else
        std::string("java");
#endif
    const auto java_root = streamfind_home() / "tools" / "java";
    if (!std::filesystem::is_directory(java_root)) return std::nullopt;
    for (const auto &entry : std::filesystem::directory_iterator(java_root)) {
        if (!entry.is_directory() || !entry.path().filename().string().starts_with("jdk-21.")) continue;
        const auto candidate = entry.path() / "bin" / executable_name;
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return std::nullopt;
}

#ifdef _WIN32
std::wstring widen(const std::string &value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::wstring windows_argument(const std::wstring &value) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        if (ch == L'\"') {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            slashes = 0;
            continue;
        }
        result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(ch);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

ProcessResult run_process(const std::filesystem::path &executable, const std::vector<std::string> &arguments) {
    std::wstring command = windows_argument(executable.wstring());
    for (const auto &argument : arguments) command += L" " + windows_argument(widen(argument));
    std::vector<wchar_t> command_line(command.begin(), command.end());
    command_line.push_back(L'\0');
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    HANDLE output_read = nullptr;
    HANDLE output_write = nullptr;
    if (!CreatePipe(&output_read, &output_write, &security, 0)) return {};
    SetHandleInformation(output_read, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags |= STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = output_write;
    startup.hStdError = output_write;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                        &startup, &process)) {
        CloseHandle(output_read);
        CloseHandle(output_write);
        return {};
    }
    CloseHandle(output_write);
    ProcessResult result;
    char buffer[4096];
    DWORD bytes_read = 0;
    while (ReadFile(output_read, buffer, sizeof(buffer), &bytes_read, nullptr) && bytes_read > 0)
        result.output.append(buffer, bytes_read);
    CloseHandle(output_read);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    result.exit_code = static_cast<int>(exit_code);
    return result;
}
#else
ProcessResult run_process(const std::filesystem::path &executable, const std::vector<std::string> &arguments) {
    std::vector<char *> argv;
    std::vector<std::string> values;
    values.reserve(arguments.size() + 1);
    values.push_back(executable.string());
    values.insert(values.end(), arguments.begin(), arguments.end());
    for (auto &value : values) argv.push_back(value.data());
    argv.push_back(nullptr);
    int output_pipe[2]{};
    if (pipe(output_pipe) != 0) return {};
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        close(output_pipe[0]);
        close(output_pipe[1]);
        return {};
    }
    posix_spawn_file_actions_adddup2(&actions, output_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, output_pipe[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, output_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, output_pipe[1]);
    pid_t pid = 0;
    const int spawn_status = posix_spawnp(&pid, executable.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(output_pipe[1]);
    if (spawn_status != 0) {
        close(output_pipe[0]);
        return {};
    }
    ProcessResult result;
    char buffer[4096];
    ssize_t bytes_read = 0;
    while (true) {
        bytes_read = read(output_pipe[0], buffer, sizeof(buffer));
        if (bytes_read < 0 && errno == EINTR) continue;
        if (bytes_read <= 0) break;
        result.output.append(buffer, static_cast<std::size_t>(bytes_read));
    }
    close(output_pipe[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return result;
    result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return result;
}
#endif

bool ensure_jena(const std::filesystem::path &home, std::string &diagnostics) {
    if (std::filesystem::exists(home / "lib")) return true;
    diagnostics = "Apache Jena SHACL validator is not available at " + home.string() +
                  ". The SDK package should contain Jena 6.2.0; reinstall the SDK package, then rerun catalogue generation.";
    return false;
}

bool report_conforms(const std::string &output) {
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue;
        const auto last = line.find_last_not_of(" \t\r");
        if (line.substr(first, last - first + 1) == "Conforms") return true;
    }
    return false;
}

}  // namespace streamfind::sdk::detail

namespace streamfind::sdk {

SemanticValidationResult validate_semantics_with_jena(const SemanticResourceSet &resources,
                                                       const std::filesystem::path &jena_home) {
    std::string diagnostics;
    if (!detail::ensure_jena(jena_home, diagnostics)) return {false, diagnostics};
    const auto java = detail::find_java();
    if (!java) return {false, "Managed Java 21 is missing. Run sfdev setup --components java before building."};
    const auto shapes = resources.core_directory / "shapes.ttl";
    if (!std::filesystem::exists(shapes)) return {false, "core semantic shapes.ttl is missing"};

    const auto &executable = *java;
    std::vector<std::string> arguments = {
        "-cp", (jena_home / "lib" / "*").generic_string(), "shacl.shacl", "validate", "--text", "--shapes", shapes.generic_string()};
    for (const auto &file : semantic_files(resources.core_directory)) {
        if (file.filename() == "shapes.ttl") continue;
        arguments.push_back("--data");
        arguments.push_back(file.generic_string());
    }
    for (const auto &directory : resources.plugin_directories)
        for (const auto &file : semantic_files(directory))
            arguments.insert(arguments.end(), {"--data", file.generic_string()});
    const auto process = detail::run_process(executable, arguments);
    const bool conforms = detail::report_conforms(process.output);
    if (process.exit_code != 0 || !conforms) {
        const auto diagnostics = process.output.empty()
            ? "Apache Jena SHACL validation failed without a validation report."
            : process.output;
        return {false, diagnostics};
    }
    std::cout << process.output;
    return {true, {}};
}

}  // namespace streamfind::sdk
