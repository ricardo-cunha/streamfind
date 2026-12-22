#include "streamfind/service/service_server.hpp"
#include "streamfind/service/service_protocol.hpp"
#include "streamfind/service/result_timing_log.hpp"
#include "streamfind/service/workflow_demo_discovery.hpp"
#include "streamfind/project_layout.hpp"
#include "streamfind/plugin_configuration.hpp"
#include "streamfind/sdk/semantic_resources.hpp"
#include "streamfind/core/vendors/openbabel.hpp"
#include "fixedEnvelopes.h"
#include "element_tables.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windows.h>
using streamfind_socket_t = SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using streamfind_socket_t = int;
#endif

namespace streamfind::service {
namespace detail {

struct IsotopePatternFormula {
    std::string natural_formula;
    double fixed_mass_delta = 0.0;
    std::vector<std::string> fixed_labels;
};

std::string isotope_formula_without_charge(const std::string &formula) {
    auto normalized = formula;
    while (!normalized.empty() && std::isspace(static_cast<unsigned char>(normalized.back())))
        normalized.pop_back();
    if (!normalized.empty() && (normalized.back() == '+' || normalized.back() == '-'))
        normalized.pop_back();
    return normalized;
}

int isotope_table_index(const std::string &symbol, int mass_number) {
    for (std::size_t index = 0; index < IsoSpec::isospec_number_of_isotopic_entries; ++index) {
        if (symbol == IsoSpec::elem_table_symbol[index] &&
            static_cast<int>(std::llround(IsoSpec::elem_table_massNo[index])) == mass_number)
            return static_cast<int>(index);
    }
    return -1;
}

int most_abundant_isotope_table_index(const std::string &symbol) {
    int best = -1;
    for (std::size_t index = 0; index < IsoSpec::isospec_number_of_isotopic_entries; ++index) {
        if (symbol != IsoSpec::elem_table_symbol[index] || IsoSpec::elem_table_Radioactive[index] ||
            IsoSpec::elem_table_probability[index] <= 0.0)
            continue;
        if (best < 0 || IsoSpec::elem_table_probability[index] > IsoSpec::elem_table_probability[best])
            best = static_cast<int>(index);
    }
    return best;
}

int nearest_isotope_table_index(double mass) {
    int best = -1;
    double best_distance = std::numeric_limits<double>::max();
    for (std::size_t index = 0; index < IsoSpec::isospec_number_of_isotopic_entries; ++index) {
        const double distance = std::abs(IsoSpec::elem_table_mass[index] - mass);
        if (distance < best_distance) {
            best = static_cast<int>(index);
            best_distance = distance;
        }
    }
    return best_distance <= 1e-3 ? best : -1;
}

IsotopePatternFormula parse_isotope_pattern_formula(const std::string &formula) {
    IsotopePatternFormula result;
    std::map<std::string, int> natural_elements;
    const auto formula_body = isotope_formula_without_charge(formula);
    if (formula_body.empty()) return {};
    const auto add_natural_element = [&natural_elements](const std::string &symbol, int count) {
        natural_elements[symbol] += count;
    };
    for (std::size_t index = 0; index < formula_body.size();) {
        if (formula_body[index] == '[') {
            const auto close = formula_body.find(']', index + 1);
            if (close == std::string::npos) return {};
            const auto token = formula_body.substr(index + 1, close - index - 1);
            std::size_t symbol_start = 0;
            while (symbol_start < token.size() && std::isdigit(static_cast<unsigned char>(token[symbol_start])))
                ++symbol_start;
            if (symbol_start == 0 || symbol_start == token.size()) return {};
            const auto mass_number = std::stoi(token.substr(0, symbol_start));
            const auto symbol = token.substr(symbol_start);
            const auto isotope_index = isotope_table_index(symbol, mass_number);
            const auto base_index = most_abundant_isotope_table_index(symbol);
            if (isotope_index < 0 || base_index < 0) return {};

            std::size_t cursor = close + 1;
            const auto count_start = cursor;
            while (cursor < formula_body.size() && std::isdigit(static_cast<unsigned char>(formula_body[cursor]))) ++cursor;
            const auto count = count_start == cursor ? 1 : std::stoi(formula_body.substr(count_start, cursor - count_start));
            if (count <= 0) return {};
            add_natural_element(symbol, count);
            result.fixed_mass_delta += static_cast<double>(count) *
                (IsoSpec::elem_table_mass[isotope_index] - IsoSpec::elem_table_mass[base_index]);
            for (int repeat = 0; repeat < count; ++repeat)
                result.fixed_labels.push_back(std::to_string(mass_number) + symbol);
            index = cursor;
            continue;
        }

        if (formula_body[index] == 'D' || formula_body[index] == 'T') {
            const int mass_number = formula_body[index] == 'D' ? 2 : 3;
            const auto isotope_index = isotope_table_index("H", mass_number);
            const auto base_index = most_abundant_isotope_table_index("H");
            if (isotope_index < 0 || base_index < 0) return {};
            ++index;
            const auto count_start = index;
            while (index < formula_body.size() && std::isdigit(static_cast<unsigned char>(formula_body[index]))) ++index;
            const auto count = count_start == index ? 1 : std::stoi(formula_body.substr(count_start, index - count_start));
            if (count <= 0) return {};
            add_natural_element("H", count);
            result.fixed_mass_delta += static_cast<double>(count) *
                (IsoSpec::elem_table_mass[isotope_index] - IsoSpec::elem_table_mass[base_index]);
            for (int repeat = 0; repeat < count; ++repeat)
                result.fixed_labels.push_back(std::to_string(mass_number) + "H");
            continue;
        }

        if (formula_body[index] < 'A' || formula_body[index] > 'Z') return {};
        std::string symbol(1, formula_body[index++]);
        if (index < formula_body.size() && formula_body[index] >= 'a' && formula_body[index] <= 'z')
            symbol.push_back(formula_body[index++]);
        const auto count_start = index;
        while (index < formula_body.size() && std::isdigit(static_cast<unsigned char>(formula_body[index]))) ++index;
        const auto count = count_start == index ? 1 : std::stoi(formula_body.substr(count_start, index - count_start));
        if (count <= 0) return {};
        add_natural_element(symbol, count);
    }
    for (const auto &[symbol, count] : natural_elements) {
        result.natural_formula += symbol;
        result.natural_formula += std::to_string(count);
    }
    return result;
}

#ifdef _WIN32
std::string pick_csv_output_file() {
    wchar_t filename[MAX_PATH]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = GetForegroundWindow();
    dialog.lpstrFile = filename;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = L"CSV files\0*.csv\0All files\0*.*\0";
    dialog.nFilterIndex = 1;
    dialog.lpstrDefExt = L"csv";
    dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&dialog)) throw std::invalid_argument("CSV output file selection cancelled");
    const int size = WideCharToMultiByte(CP_UTF8, 0, filename, -1, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, filename, -1, result.data(), size, nullptr, nullptr);
    result.pop_back();
    return result;
}

std::string utf8(const std::wstring &value) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::vector<std::string> pick_files(const std::vector<std::string> &extensions) {
    const auto wildcard = [](const std::string &extension) {
        return (extension.starts_with('.') ? "*" : "*.") + extension;
    };
    std::wstring filter = L"Supported files (";
    for (std::size_t index = 0; index < extensions.size(); ++index) {
        if (index) filter += L", ";
        const auto pattern = wildcard(extensions[index]);
        filter += std::wstring(pattern.begin(), pattern.end());
    }
    filter += L")";
    filter.push_back(L'\0');
    for (const auto &extension : extensions) {
        if (filter.back() != L'\0') filter += L';';
        const auto pattern = wildcard(extension);
        filter += std::wstring(pattern.begin(), pattern.end());
    }
    filter.push_back(L'\0');
    filter += L"All files";
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    std::vector<wchar_t> buffer(32768);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = GetForegroundWindow();
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrFilter = filter.c_str();
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) throw std::invalid_argument("file selection cancelled");

    std::vector<std::string> result;
    const wchar_t *value = buffer.data();
    const std::wstring first(value);
    value += first.size() + 1;
    if (*value == L'\0') {
        result.push_back(utf8(first));
        return result;
    }
    while (*value != L'\0') {
        result.push_back(utf8(first + L"\\" + value));
        value += std::wcslen(value) + 1;
    }
    return result;
}

std::vector<std::string> pick_folders() {
    BROWSEINFOW dialog{};
    dialog.hwndOwner = GetForegroundWindow();
    dialog.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    const auto item = SHBrowseForFolderW(&dialog);
    if (!item) throw std::invalid_argument("folder selection cancelled");
    wchar_t path[MAX_PATH]{};
    const auto resolved = SHGetPathFromIDListW(item, path);
    CoTaskMemFree(item);
    if (!resolved) throw std::invalid_argument("selected folder path could not be resolved");
    return {utf8(path)};
}

std::vector<std::string> pick_paths(const std::vector<std::string> &extensions) {
    const auto choice = MessageBoxW(
        GetForegroundWindow(),
        L"Choose mass-spectrometry files, or choose a vendor folder such as an Agilent .d directory.",
        L"Choose analysis paths",
        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (choice == IDYES) return pick_files(extensions);
    if (choice == IDNO) return pick_folders();
    throw std::invalid_argument("path selection cancelled");
}
#endif

bool browsable_directory(const std::filesystem::path &path) {
    std::error_code error;
    const std::filesystem::directory_iterator probe(path, error);
    (void)probe;
    return !error;
}

Json browse_file_system(const std::string &requested_path) {
    Json shortcuts = Json::array();
    const auto add_shortcut = [&](const std::string &name, const std::filesystem::path &path) {
        std::error_code error;
        if (std::filesystem::is_directory(path, error) && !error && browsable_directory(path))
            shortcuts.push_back(Json{{"name", name}, {"path", path_to_utf8(path)}, {"isDirectory", true}});
    };
#ifdef _WIN32
    shortcuts.push_back(Json{{"name", "This PC"}, {"path", ""}, {"isDirectory", true}});
    const auto add_known_folder = [&](const std::string &name, const KNOWNFOLDERID &folder_id) {
        PWSTR raw_path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(folder_id, KF_FLAG_DEFAULT, nullptr, &raw_path))) {
            add_shortcut(name, std::filesystem::path(raw_path));
            CoTaskMemFree(raw_path);
        }
    };
    add_known_folder("Home", FOLDERID_Profile);
    add_known_folder("Documents", FOLDERID_Documents);
    add_known_folder("Downloads", FOLDERID_Downloads);
    add_known_folder("Desktop", FOLDERID_Desktop);
    add_known_folder("Pictures", FOLDERID_Pictures);
    add_known_folder("Music", FOLDERID_Music);
    add_known_folder("Videos", FOLDERID_Videos);
#else
    add_shortcut("File system", std::filesystem::path("/"));
    if (const char *home_value = std::getenv("HOME"); home_value && *home_value) {
        const auto home = std::filesystem::path(home_value);
        add_shortcut("Home", home);
        for (const auto *name : {"Documents", "Downloads", "Desktop", "Pictures", "Music", "Videos"})
            add_shortcut(name, home / name);
    }
#endif
#ifdef _WIN32
    if (requested_path.empty()) {
        Json entries = Json::array();
        const auto drives = GetLogicalDrives();
        for (unsigned int index = 0; index < 26; ++index) {
            if ((drives & (1u << index)) == 0) continue;
            const std::string drive{static_cast<char>('A' + index), ':', '\\'};
            entries.push_back(Json{{"name", drive}, {"path", drive}, {"isDirectory", true}});
        }
        return Json{{"path", ""}, {"entries", std::move(entries)}, {"shortcuts", std::move(shortcuts)}};
    }
#endif
    const auto root = requested_path.empty() ? std::filesystem::current_path() : path_from_utf8(requested_path);
    if (!std::filesystem::exists(root) || !std::filesystem::is_directory(root))
        throw std::invalid_argument("filesystem browse path is not a directory");
    Json entries = Json::array();
    for (const auto &entry : std::filesystem::directory_iterator(root)) {
        const auto status = entry.symlink_status();
        if (std::filesystem::is_symlink(status)) continue;
        const bool directory = std::filesystem::is_directory(status);
        if (directory && !browsable_directory(entry.path())) continue;
        Json item{{"name", path_to_utf8(entry.path().filename())},
                  {"path", path_to_utf8(entry.path())},
                  {"isDirectory", directory}};
        if (!directory && std::filesystem::is_regular_file(status)) item["size"] = std::filesystem::file_size(entry.path());
        entries.push_back(std::move(item));
    }
    std::sort(entries.begin(), entries.end(), [](const Json &left, const Json &right) {
        if (left.at("isDirectory") != right.at("isDirectory")) return left.at("isDirectory").get<bool>();
        return left.at("name").get<std::string>() < right.at("name").get<std::string>();
    });
    return Json{{"path", path_to_utf8(root)}, {"entries", std::move(entries)}, {"shortcuts", std::move(shortcuts)}};
}
void close_socket(std::intptr_t socket) {
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(socket));
#else
    close(static_cast<int>(socket));
#endif
}

std::string header_value(const std::string &headers, std::string_view name) {
    std::string lowered_headers = headers;
    std::string lowered_name(name);
    for (auto &character : lowered_headers) character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    for (auto &character : lowered_name) character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    const auto start = lowered_headers.find(lowered_name + ":");
    if (start == std::string::npos) return {};
    const auto value_start = headers.find_first_not_of(" \t", start + name.size() + 1);
    const auto end = headers.find("\r\n", value_start);
    return headers.substr(value_start, end - value_start);
}

std::string percent_decode(std::string value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] == '%' && index + 2 < value.size()) {
            const auto digit = [](char character) -> int {
                if (character >= '0' && character <= '9') return character - '0';
                if (character >= 'a' && character <= 'f') return character - 'a' + 10;
                if (character >= 'A' && character <= 'F') return character - 'A' + 10;
                return -1;
            };
            const auto high = digit(value[index + 1]);
            const auto low = digit(value[index + 2]);
            if (high >= 0 && low >= 0) {
                result.push_back(static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        result.push_back(value[index]);
    }
    return result;
}

std::string base64(const std::array<unsigned char, 20> &input) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    for (std::size_t i = 0; i < input.size(); i += 3) {
        const auto a = input[i];
        const auto b = i + 1 < input.size() ? input[i + 1] : 0;
        const auto c = i + 2 < input.size() ? input[i + 2] : 0;
        result += alphabet[a >> 2];
        result += alphabet[((a & 3) << 4) | (b >> 4)];
        result += i + 1 < input.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
        result += i + 2 < input.size() ? alphabet[c & 63] : '=';
    }
    return result;
}

std::array<unsigned char, 20> sha1(std::string_view input) {
    std::vector<unsigned char> data(input.begin(), input.end());
    const auto bits = static_cast<std::uint64_t>(data.size()) * 8;
    data.push_back(0x80);
    while (data.size() % 64 != 56) data.push_back(0);
    for (int i = 7; i >= 0; --i) data.push_back(static_cast<unsigned char>(bits >> (i * 8)));
    std::uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;
    for (std::size_t offset = 0; offset < data.size(); offset += 64) {
        std::array<std::uint32_t, 80> w{};
        for (int i = 0; i < 16; ++i) w[i] = (data[offset + i * 4] << 24) | (data[offset + i * 4 + 1] << 16) | (data[offset + i * 4 + 2] << 8) | data[offset + i * 4 + 3];
        for (int i = 16; i < 80; ++i) w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        auto a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            const auto f = i < 20 ? ((b & c) | ((~b) & d)) : i < 40 ? (b ^ c ^ d) : i < 60 ? ((b & c) | (b & d) | (c & d)) : (b ^ c ^ d);
            const auto k = i < 20 ? 0x5A827999u : i < 40 ? 0x6ED9EBA1u : i < 60 ? 0x8F1BBCDCu : 0xCA62C1D6u;
            const auto temp = std::rotl(a, 5) + f + e + k + w[i]; e = d; d = c; c = std::rotl(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    std::array<unsigned char, 20> result{};
    const std::array<std::uint32_t, 5> words{h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) for (int j = 0; j < 4; ++j) result[i * 4 + j] = static_cast<unsigned char>(words[i] >> (24 - j * 8));
    return result;
}

void send_all(std::intptr_t socket, const std::string &data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
#ifdef _WIN32
        const auto count = send(static_cast<SOCKET>(socket), data.data() + sent, static_cast<int>(data.size() - sent), 0);
#else
        const auto count = send(static_cast<int>(socket), data.data() + sent, data.size() - sent, 0);
#endif
        if (count <= 0) throw std::runtime_error("socket send failed");
        sent += static_cast<std::size_t>(count);
    }
}

void send_http(std::intptr_t socket, int status, const Json &body,
               std::string_view timing_endpoint = {}, std::string_view timing_session_id = {}) {
    const bool timing_enabled = !timing_endpoint.empty() && result_timing_log_enabled();
    const auto serialization_started = timing_enabled ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    const auto text = body.dump();
    const auto serialization_ms = timing_enabled ? std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - serialization_started).count() : 0.0;
    const auto reason = status == 409 ? "Conflict" : "OK";
    const auto send_started = timing_enabled ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    send_all(socket, "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(text.size()) + "\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, DELETE, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nConnection: close\r\n\r\n" + text);
    if (timing_enabled) {
        const auto send_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - send_started).count();
        append_result_timing_log(Json{
            {"event", "result_http_response"}, {"endpoint", timing_endpoint},
            {"session_id", timing_session_id}, {"body_bytes", text.size()},
            {"serialization_ms", serialization_ms}, {"socket_send_ms", send_ms}});
    }
}

bool path_within(const std::filesystem::path &root, const std::filesystem::path &value) {
    const auto canonical_root = std::filesystem::weakly_canonical(root);
    const auto canonical_value = std::filesystem::weakly_canonical(value);
    auto root_it = canonical_root.begin();
    auto value_it = canonical_value.begin();
    for (; root_it != canonical_root.end(); ++root_it, ++value_it)
        if (value_it == canonical_value.end() || *root_it != *value_it) return false;
    return true;
}

void send_file(std::intptr_t socket, const std::filesystem::path &root, const std::string &request_path) {
    const auto relative = request_path == "/" ? std::filesystem::path("index.html") : std::filesystem::path(request_path.substr(1));
    if (relative.empty() || relative.string().find("..") != std::string::npos) {
        send_http(socket, 404, Json{{"error", "application asset not found"}});
        return;
    }
    const auto file = std::filesystem::weakly_canonical(root / relative);
    if (!std::filesystem::exists(file) || !path_within(root, file)) {
        send_http(socket, 404, Json{{"error", "application asset not found"}});
        return;
    }
    std::ifstream input(file, std::ios::binary);
    const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto extension = file.extension().string();
    const auto content_type = extension == ".html" ? "text/html; charset=utf-8" : (extension == ".js" || extension == ".mjs") ? "text/javascript; charset=utf-8" : extension == ".css" ? "text/css; charset=utf-8" : extension == ".json" ? "application/json; charset=utf-8" : extension == ".png" ? "image/png" : extension == ".svg" ? "image/svg+xml" : "application/octet-stream";
    send_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: " + std::string(content_type) + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n" + body);
}

std::string websocket_frame(const std::string &payload, unsigned char opcode = 0x1) {
    std::string frame{static_cast<char>(0x80 | opcode)};
    if (payload.size() < 126) frame.push_back(static_cast<char>(payload.size()));
    else if (payload.size() <= 65535) { frame.push_back(126); frame.push_back(static_cast<char>(payload.size() >> 8)); frame.push_back(static_cast<char>(payload.size())); }
    else {
        frame.push_back(127);
        const auto payload_size = static_cast<std::uint64_t>(payload.size());
        for (int shift = 56; shift >= 0; shift -= 8)
            frame.push_back(static_cast<char>(payload_size >> shift));
    }
    return frame + payload;
}

bool receive_exact(std::intptr_t socket, unsigned char *buffer, std::size_t size) {
    std::size_t received = 0;
    while (received < size) {
#ifdef _WIN32
        const auto count = recv(static_cast<SOCKET>(socket), reinterpret_cast<char *>(buffer + received), static_cast<int>(size - received), 0);
#else
        const auto count = recv(static_cast<int>(socket), buffer + received, size - received, 0);
#endif
        if (count <= 0) return false;
        received += static_cast<std::size_t>(count);
    }
    return true;
}

std::string read_text_file(const std::filesystem::path &path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("unable to read workflow demo: " + path.string());
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

std::vector<std::filesystem::path> viewer_roots(const std::vector<std::filesystem::path> &configured_roots) {
    std::vector<std::filesystem::path> roots = configured_roots;
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    return roots;
}

Json installed_viewer_manifest(const std::vector<std::filesystem::path> &configured_roots,
                               const std::vector<std::string> &enabled_viewers) {
    Json plugins = Json::array();
    std::set<std::string> ids;
    const std::set<std::string> enabled(enabled_viewers.begin(), enabled_viewers.end());
    for (const auto &root : viewer_roots(configured_roots)) {
        if (!std::filesystem::is_directory(root)) continue;
        for (const auto &entry : std::filesystem::recursive_directory_iterator(root)) {
            if (!entry.is_regular_file() || entry.path().filename() != "plugin.manifest.json") continue;
            try {
                const auto package_root = entry.path().parent_path();
                auto manifest = Json::parse(read_text_file(entry.path()));
                if (!manifest.is_object() || manifest.value("kind", "") != "viewer") continue;
                const auto id = manifest.value("id", std::string{});
                const auto version = manifest.value("version", std::string{});
                if (id.empty() || version.empty()) continue;
                if (!enabled.contains(id)) continue;
                const auto activation_path = package_root / "activation.json";
                if (std::filesystem::is_regular_file(activation_path)) {
                    const auto activation = Json::parse(read_text_file(activation_path));
                    if (!activation.value("active", false) || activation.value("id", std::string{}) != id ||
                        activation.value("version", std::string{}) != version) continue;
                    if (activation.contains("package_digest")) manifest["packageDigest"] = activation.at("package_digest");
                } else if (!manifest.value("active", false)) continue;
                auto entry_file = manifest.value("entry", std::string("viewer.mjs"));
                const auto bundle = std::filesystem::weakly_canonical(package_root / entry_file);
                if (!std::filesystem::is_regular_file(bundle) || !path_within(package_root, bundle)) continue;
                manifest.erase("active");
                const auto route = manifest.value("route", std::string("/viewers/"));
                manifest.erase("route");
                manifest["entry"] = route +
                    std::filesystem::relative(bundle, root).generic_string();
                if (manifest.contains("css") && manifest["css"].is_array()) {
                    for (auto &stylesheet : manifest["css"]) {
                        if (!stylesheet.is_string()) throw std::invalid_argument("viewer stylesheet must be a string");
                        const auto stylesheet_file = std::filesystem::weakly_canonical(
                            package_root / stylesheet.get<std::string>());
                        if (!std::filesystem::is_regular_file(stylesheet_file) ||
                            !path_within(package_root, stylesheet_file))
                            throw std::invalid_argument("viewer stylesheet is outside its package");
                        stylesheet = route +
                            std::filesystem::relative(stylesheet_file, root).generic_string();
                    }
                }
                if (!ids.insert(id).second) continue;
                plugins.push_back(std::move(manifest));
            } catch (const std::exception &) {
                // A broken optional viewer cannot prevent the bundled app from starting.
            }
        }
    }
    return plugins;
}

void send_combined_plugin_manifest(std::intptr_t socket, const std::filesystem::path &application_root,
                                   const std::vector<std::filesystem::path> &viewer_deployment_roots,
                                   const std::vector<std::string> &enabled_viewers) {
    Json result = Json::object();
    const auto base = application_root / "plugins.json";
    if (std::filesystem::is_regular_file(base)) {
        try { result = Json::parse(read_text_file(base)); } catch (const std::exception &) {}
    }
    if (!result.is_object()) result = Json::object();
    if (!result.contains("plugins") || !result["plugins"].is_array()) result["plugins"] = Json::array();
    for (const auto &plugin : installed_viewer_manifest(viewer_deployment_roots, enabled_viewers)) result["plugins"].push_back(plugin);
    send_http(socket, 200, result);
}

void send_viewer_file(std::intptr_t socket, const std::vector<std::filesystem::path> &viewer_deployment_roots,
                      const std::string &request_path) {
    const std::string prefix = "/viewers/";
    const auto relative_text = request_path.substr(prefix.size());
    const auto relative = std::filesystem::path(relative_text);
    if (relative.empty() || relative.is_absolute() || relative_text.find("..") != std::string::npos) {
        send_http(socket, 404, Json{{"error", "viewer asset not found"}});
        return;
    }
    for (const auto &root : viewer_roots(viewer_deployment_roots)) {
        const auto file = root / relative;
        if (std::filesystem::is_regular_file(file) && path_within(root, file)) {
            send_file(socket, root, "/" + relative.generic_string());
            return;
        }
    }
    send_http(socket, 404, Json{{"error", "viewer asset not found"}});
}

void send_viewer_runtime_module(std::intptr_t socket, const std::string &request_path) {
    static const std::map<std::string, std::string> modules = {
        {"/extensions/runtime/react.mjs", R"JS(const runtime = globalThis.__streamfindReact;
if (!runtime) throw new Error('streamfind React runtime is unavailable');
export default runtime.default ?? runtime;
export const Children = runtime.Children;
export const Component = runtime.Component;
export const Fragment = runtime.Fragment;
export const createContext = runtime.createContext;
export const createElement = runtime.createElement;
export const forwardRef = runtime.forwardRef;
export const memo = runtime.memo;
export const useCallback = runtime.useCallback;
export const useEffect = runtime.useEffect;
export const useMemo = runtime.useMemo;
export const useRef = runtime.useRef;
export const useState = runtime.useState;
export const useSyncExternalStore = runtime.useSyncExternalStore;
export const useContext = runtime.useContext;
)JS"},
        {"/extensions/runtime/jsx-runtime.mjs", R"JS(const runtime = globalThis.__streamfindJsxRuntime;
if (!runtime) throw new Error('streamfind JSX runtime is unavailable');
export const Fragment = runtime.Fragment;
export const jsx = runtime.jsx;
export const jsxs = runtime.jsxs;
)JS"},
        {"/extensions/runtime/jsx-dev-runtime.mjs", R"JS(const runtime = globalThis.__streamfindJsxRuntime;
if (!runtime) throw new Error('streamfind JSX runtime is unavailable');
export const Fragment = runtime.Fragment;
export const jsxDEV = runtime.jsxDEV ?? runtime.jsx;
)JS"},
        {"/extensions/runtime/react-dom.mjs", R"JS(const runtime = globalThis.__streamfindReactDom;
if (!runtime) throw new Error('streamfind ReactDOM runtime is unavailable');
export default runtime.default ?? runtime;
export const createPortal = runtime.createPortal;
export const flushSync = runtime.flushSync;
)JS"},
        {"/extensions/runtime/react-dom-client.mjs", R"JS(const runtime = globalThis.__streamfindReactDomClient;
if (!runtime) throw new Error('streamfind ReactDOM client runtime is unavailable');
export const createRoot = runtime.createRoot;
export const hydrateRoot = runtime.hydrateRoot;
)JS"},
        {"/extensions/runtime/viewer-sdk.mjs", R"JS(const runtime = globalThis.__streamfindViewerSdk;
if (!runtime) throw new Error('streamfind viewer SDK runtime is unavailable');
export const VIEWER_SDK_API_VERSION = runtime.VIEWER_SDK_API_VERSION;
export const FRONTEND_PLUGIN_API_VERSION = runtime.FRONTEND_PLUGIN_API_VERSION;
export const FRONTEND_PLUGIN_MANIFEST_KIND = runtime.FRONTEND_PLUGIN_MANIFEST_KIND;
export const FRONTEND_PLUGIN_MANIFEST_SCHEMA_VERSION = runtime.FRONTEND_PLUGIN_MANIFEST_SCHEMA_VERSION;
export const artifactContractMatches = runtime.artifactContractMatches;
export const isQualifiedArtifactContract = runtime.isQualifiedArtifactContract;
export const localArtifactContract = runtime.localArtifactContract;
)JS"},
    };
    const auto module = modules.find(request_path);
    if (module == modules.end()) {
        send_http(socket, 404, Json{{"error", "viewer runtime module not found"}});
        return;
    }
    const auto &body = module->second;
    send_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/javascript; charset=utf-8\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n" + body);
}

}  // namespace detail

EventBroker::EventBroker() : worker_([this] { run(); }) {}

EventBroker::~EventBroker() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    condition_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void EventBroker::add(std::intptr_t socket) {
    std::lock_guard lock(mutex_);
    if (std::find(clients_.begin(), clients_.end(), socket) == clients_.end())
        clients_.push_back(socket);
}

void EventBroker::remove(std::intptr_t socket) {
    std::lock_guard lock(mutex_);
    clients_.erase(std::remove(clients_.begin(), clients_.end(), socket), clients_.end());
}

std::string event_project_id(const Json &event) {
    const auto project = event.find("project");
    if (project == event.end() || project->is_null()) return {};
    if (project->is_string()) return project->get<std::string>();
    if (project->is_object()) {
        const auto session_id = project->find("session_id");
        if (session_id != project->end() && session_id->is_string()) return session_id->get<std::string>();
    }
    return {};
}

void EventBroker::publish(const Json &event) {
    Json queued = event;
    {
        std::lock_guard lock(mutex_);
        queued["event_id"] = next_event_id_++;
        queued["timestamp_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto project = event_project_id(queued);
        if (!project.empty()) {
            static constexpr std::size_t max_history_events = 32768;
            auto &project_history = history_[project];
            if (project_history.size() >= max_history_events) project_history.pop_front();
            project_history.push_back(queued);
        }
        static constexpr std::size_t max_pending_events = 8192;
        if (pending_.size() >= max_pending_events) pending_.pop_front();
        pending_.push_back(std::move(queued));
    }
    condition_.notify_one();
}

Json EventBroker::history(const std::string &project_id, std::uint64_t after_event_id,
                          std::size_t limit) const {
    std::lock_guard lock(mutex_);
    const auto found = history_.find(project_id);
    Json events = Json::array();
    if (found == history_.end())
        return Json{{"project", project_id}, {"events", events}, {"has_more", false},
                    {"oldest_event_id", nullptr}, {"latest_event_id", nullptr}, {"gap", false}};
    limit = std::clamp<std::size_t>(limit, 1, 20000);
    for (const auto &event : found->second) {
        if (event.value("event_id", std::uint64_t{0}) <= after_event_id) continue;
        if (events.size() >= limit) break;
        events.push_back(event);
    }
    const auto &project_history = found->second;
    const auto oldest = project_history.front().value("event_id", std::uint64_t{0});
    const auto latest = project_history.back().value("event_id", std::uint64_t{0});
    const bool gap = after_event_id != 0 && after_event_id + 1 < oldest;
    const bool has_more = !events.empty() && events.back().value("event_id", std::uint64_t{0}) < latest;
    return Json{{"project", project_id}, {"events", events}, {"has_more", has_more},
                {"oldest_event_id", oldest}, {"latest_event_id", latest}, {"gap", gap}};
}

void EventBroker::run() {
    while (true) {
        Json event;
        std::vector<std::intptr_t> clients;
        {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (stopping_ && pending_.empty()) return;
            event = std::move(pending_.front());
            pending_.pop_front();
            clients = clients_;
        }
        const auto frame = detail::websocket_frame(event.dump());
        std::vector<int> failed;
        for (const auto socket : clients) {
            try { detail::send_all(socket, frame); }
            catch (...) { failed.push_back(socket); }
        }
        if (!failed.empty()) {
            std::lock_guard lock(mutex_);
            for (const auto socket : failed)
                clients_.erase(std::remove(clients_.begin(), clients_.end(), socket), clients_.end());
        }
    }
}

ServiceServer::ServiceServer(std::uint16_t port, const std::filesystem::path &configuration_path,
    const std::filesystem::path &application_root, Json service_identity, std::string service_token)
    : port_(port), application_root_(application_root), runtime_root_(configuration_path.parent_path()),
      service_identity_(std::move(service_identity)), service_token_(std::move(service_token)),
      projects_(operations_, configuration_path, port) {
    projects_.set_operation_log_callback([this](const std::string &session_id, std::string_view operation_id, std::string_view message) {
        Json event{{"type", "operation.log"}, {"project", session_id},
                   {"payload", Json{{"level", "info"}, {"message", std::string(message)}}}};
        if (!operation_id.empty()) event["operation_id"] = std::string(operation_id);
        if (!operation_id.empty()) {
            const auto runtime = projects_.operation_snapshot(session_id, std::string(operation_id));
            if (runtime.value("worker", Json(nullptr)).is_object())
                event["payload"]["worker"] = runtime.at("worker");
        }
        events_.publish(event);
    });
    projects_.set_operation_event_callback([this](const std::string &session_id, std::string_view operation_id, std::string_view type, const Json &payload) {
        Json event{{"type", std::string(type)}, {"project", session_id}, {"payload", payload}};
        if (!operation_id.empty()) event["operation_id"] = std::string(operation_id);
        events_.publish(event);
    });
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("Winsock initialization failed");
#endif
    const auto extension_configuration = load_plugin_configuration_file(configuration_path);
    if (!extension_configuration.valid) throw std::runtime_error(extension_configuration.diagnostics);
    viewer_deployment_roots_ = extension_configuration.configuration.viewer_deployment_roots;
    enabled_viewers_ = extension_configuration.configuration.enabled_viewers;
    plugin_runtime_.load(configuration_path, methods_, operations_);
    projects_.set_plugin_snapshot(plugin_runtime_.status());
}
ServiceServer::~ServiceServer() { stop();
#ifdef _WIN32
    WSACleanup();
#endif
}

static void resolve_demo_paths(Json &value, const std::filesystem::path &demo_directory,
                               const std::filesystem::path &data_directory) {
    if (value.is_array()) {
        for (auto &item : value) resolve_demo_paths(item, demo_directory, data_directory);
    } else if (value.is_string()) {
        const auto text = value.get<std::string>();
        const std::filesystem::path *root = nullptr;
        std::string_view relative;
        if (text.starts_with("example-data:")) {
            root = &data_directory;
            relative = std::string_view(text).substr(13);
        } else if (text.starts_with("demo-resource:")) {
            root = &demo_directory;
            relative = std::string_view(text).substr(14);
        }
        if (root == nullptr) return;
        const auto path = std::filesystem::u8path(relative);
        if (path.empty() || path.has_root_path() ||
            std::find(path.begin(), path.end(), std::filesystem::path("..")) != path.end())
            throw std::invalid_argument("Invalid workflow demo resource path");
        const auto resolved = std::filesystem::absolute(*root / path).generic_u8string();
        value = std::string(resolved.begin(), resolved.end());
    }
}

Json ServiceServer::workflow_demos() const {
    Json workflows = Json::array();
    auto files = detail::workflow_demo_files(application_root_.parent_path());
    if (files.empty() && runtime_root_ != application_root_.parent_path())
        files = detail::workflow_demo_files(runtime_root_);
    const auto *configured_data = std::getenv("STREAMFIND_EXAMPLE_DATA_ROOT");
    const auto data_directory = configured_data && *configured_data
        ? std::filesystem::u8path(configured_data)
        : sdk::streamfind_home() / "streamfind.data" / "data";
    for (const auto &file : files) {
        try {
            auto document = Json::parse(detail::read_text_file(file));
            for (auto &operation : document.at("operations"))
                for (auto &[key, value] : operation.at("parameters").items()) {
                    (void)key;
                    resolve_demo_paths(value, file.parent_path(), data_directory);
                }
            auto parsed = Workflow::from_json(document);
            parsed.validate(operations_);
            Json metadata = parsed.metadata;
            const auto id = parsed.workflow_id.empty() ? file.stem().string() : parsed.workflow_id;
            workflows.push_back({
                {"id", id},
                {"name", metadata.value("name", parsed.metadata.value("name", id))},
                {"description", metadata.value("description", "Workflow demonstration")},
                {"use_case", metadata.value("use_case", "")},
                {"plugin", metadata.value("plugin", "")},
                {"metadata", metadata},
                {"workflow", parsed.to_json()}
            });
        } catch (const std::exception &) {
            // Invalid demos are not exposed; release validation should catch them.
        }
    }
    return workflows;
}

void ServiceServer::stop() {
    stopping_.store(true);
    const auto listener = listener_.load();
    if (listener == -1) return;
#ifdef _WIN32
    ::shutdown(static_cast<SOCKET>(listener), SD_BOTH);
#else
    ::shutdown(static_cast<int>(listener), SHUT_RDWR);
#endif
}

void ServiceServer::handle_client(std::intptr_t socket) {
    const auto publish_project_updated = [this](const std::string &session_id) {
        for (const auto &project : projects_.list()) {
            if (project.session_id == session_id) {
                events_.publish(Json{{"type", "project.updated"}, {"project", project}});
                return;
            }
        }
    };
    try {
        std::string request;
        std::array<char, 8192> buffer{};
        for (;;) {
#ifdef _WIN32
            const auto count = recv(static_cast<SOCKET>(socket), buffer.data(), static_cast<int>(buffer.size()), 0);
#else
            const auto count = recv(static_cast<int>(socket), buffer.data(), buffer.size(), 0);
#endif
            if (count <= 0) break;
            request.append(buffer.data(), static_cast<std::size_t>(count));
            const auto header_end = request.find("\x0d\x0a\x0d\x0a");
            if (header_end == std::string::npos) continue;
            std::size_t content_length = 0;
            const auto content_length_text = detail::header_value(
                request.substr(0, header_end), "Content-Length");
            if (!content_length_text.empty()) {
                try { content_length = std::stoull(content_length_text); }
                catch (...) { throw std::runtime_error("invalid Content-Length header"); }
            }
            if (request.size() >= header_end + 4 + content_length) break;
        }
        const auto separator = request.find("\r\n\r\n");
        if (separator == std::string::npos) throw std::runtime_error("invalid HTTP request");
        const auto headers = request.substr(0, separator);
        const auto first_end = headers.find("\r\n");
        const auto first = headers.substr(0, first_end);
        std::istringstream line(first);
        std::string method, path, version;
        line >> method >> path >> version;
        const auto query_marker = path.find('?');
        const auto route = query_marker == std::string::npos ? path : path.substr(0, query_marker);
        const auto query = query_marker == std::string::npos ? std::string{} : path.substr(query_marker + 1);
        const auto query_value = [&](const std::string &name) {
            const auto prefix = name + "=";
            std::size_t begin = 0;
            while (begin < query.size()) {
                const auto end = query.find('&', begin);
                const auto part = query.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
                if (part.rfind(prefix, 0) == 0) return detail::percent_decode(part.substr(prefix.size()));
                if (end == std::string::npos) break;
                begin = end + 1;
            }
            return std::string{};
        };
        if (std::filesystem::exists(application_root_)) {
            const auto host = detail::header_value(headers, "Host");
            const auto origin = detail::header_value(headers, "Origin");
            const auto local_origin = std::string("http://127.0.0.1:") + std::to_string(port_);
            const auto branded_origin = std::string("http://streamfind.localhost:") + std::to_string(port_);
            const auto is_loopback_origin = origin.rfind("http://127.0.0.1:", 0) == 0 ||
                origin.rfind("http://localhost:", 0) == 0 ||
                origin.rfind("http://streamfind.localhost:", 0) == 0;
            if (host != std::string("127.0.0.1:") + std::to_string(port_) && host != std::string("streamfind.localhost:") + std::to_string(port_)) {
                detail::send_http(socket, 403, Json{{"error", "invalid streamfind host"}});
                return;
            }
            if (!origin.empty() && origin != local_origin && origin != branded_origin &&
                !is_loopback_origin) {
                detail::send_http(socket, 403, Json{{"error", "invalid streamfind origin"}});
                return;
            }
        }
        if (path == "/events" && detail::header_value(headers, "Upgrade") == "websocket") {
            const auto key = detail::header_value(headers, "Sec-WebSocket-Key");
            const auto accept = detail::base64(detail::sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
            detail::send_all(socket, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n");
            events_.add(socket);
            for (;;) {
                unsigned char frame_header[2]{};
                if (!detail::receive_exact(socket, frame_header, sizeof(frame_header))) break;
                const auto opcode = static_cast<unsigned char>(frame_header[0] & 0x0F);
                const auto masked = (frame_header[1] & 0x80) != 0;
                std::uint64_t payload_size = frame_header[1] & 0x7F;
                if (payload_size == 126) {
                    unsigned char extended[2]{};
                    if (!detail::receive_exact(socket, extended, sizeof(extended))) break;
                    payload_size = (static_cast<std::uint64_t>(extended[0]) << 8) | extended[1];
                } else if (payload_size == 127) {
                    unsigned char extended[8]{};
                    if (!detail::receive_exact(socket, extended, sizeof(extended))) break;
                    payload_size = 0;
                    for (const auto byte : extended) payload_size = (payload_size << 8) | byte;
                }
                if (payload_size > 1024 * 1024) break;
                unsigned char mask[4]{};
                if (masked && !detail::receive_exact(socket, mask, sizeof(mask))) break;
                std::vector<unsigned char> payload(static_cast<std::size_t>(payload_size));
                if (!payload.empty() && !detail::receive_exact(socket, payload.data(), payload.size())) break;
                if (masked) for (std::size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
                if (opcode == 0x8) {
                    detail::send_all(socket, detail::websocket_frame(std::string("\x03\xE8", 2), 0x8));
                    break;
                }
                if (opcode == 0x9) detail::send_all(socket, detail::websocket_frame(std::string(payload.begin(), payload.end()), 0xA));
            }
            events_.remove(socket);
        } else {
            const auto body_start = separator + 4;
            const auto body = body_start < request.size() ? request.substr(body_start) : std::string{};
            if (method == "OPTIONS") detail::send_http(socket, 204, Json::object());
            else if (method == "GET" && path == "/plugins.json")
                detail::send_combined_plugin_manifest(socket, application_root_, viewer_deployment_roots_, enabled_viewers_);
            else if (method == "GET" && path.rfind("/extensions/runtime/", 0) == 0)
                detail::send_viewer_runtime_module(socket, path);
            else if (method == "GET" && path.rfind("/viewers/", 0) == 0)
                detail::send_viewer_file(socket, viewer_deployment_roots_, path);
            else if (method == "GET" && std::filesystem::exists(application_root_) &&
                     (path == "/" || path.rfind("/assets/", 0) == 0))
                detail::send_file(socket, application_root_, path);
            else if (method == "GET" && path == "/health") {
                auto health = projects_.health_snapshot();
                health["health"] = "healthy";
                if (!service_identity_.empty()) health["service_instance"] = service_identity_;
                detail::send_http(socket, 200, health);
            }
            else if (method == "GET" && path == "/session") {
                Json session = SessionDto{};
                if (!service_identity_.empty()) session["service_instance"] = service_identity_;
                session["projects"] = projects_.list();
                detail::send_http(socket, 200, session);
            }
            else if (method == "GET" && path == "/events") {
                Json activity = Json::array();
                for (const auto &project : projects_.list()) {
                    const Json project_json = project;
                    const auto session_id = project_json.value("session_id", std::string{});
                    if (!session_id.empty()) activity.push_back(events_.history(session_id, 0, 200));
                }
                detail::send_http(socket, 200, Json{{"service_instance", service_identity_}, {"activity", activity}});
            }
            else if (method == "POST" && path == "/service/stop") {
                if (service_token_.empty() || detail::header_value(headers, "X-streamfind-Token") != service_token_)
                    throw std::invalid_argument("service authentication failed");
                detail::send_http(socket, 202, Json{{"state", "stopping"}});
                stop();
            }
            else if (method == "POST" && path == "/chemistry/structure-svg") {
                const auto input = Json::parse(body);
                const auto optional_string = [&input](const char *key) {
                    const auto it = input.find(key);
                    if (it == input.end() || it->is_null()) return std::string{};
                    return it->get<std::string>();
                };
                const auto result = ::streamfind::core::vendors::openbabel::render_structure_svg(
                    optional_string("smiles"),
                    optional_string("inchi"),
                    std::clamp(input.value("width", 320), 80, 1600),
                    std::clamp(input.value("height", 240), 80, 1200),
                    optional_string("bond_color"));
                if (!result.ok) detail::send_http(socket, 422, Json{{"error", result.error}});
                else detail::send_http(socket, 200, Json{{"svg", result.svg}});
            }
            else if (method == "POST" && path == "/chemistry/isotope-pattern") {
                const auto input = Json::parse(body);
                const auto formula = input.value("formula", std::string{});
                if (formula.empty()) throw std::invalid_argument("formula is required");
                const auto parsed_formula = detail::parse_isotope_pattern_formula(formula);
                if (parsed_formula.natural_formula.empty())
                    throw std::invalid_argument("invalid formula or isotope label");
                const auto &normalized_formula = parsed_formula.natural_formula;
                const auto formula_body = detail::isotope_formula_without_charge(formula);
                std::vector<std::string> element_symbols;
                for (std::size_t index = 0; index < formula_body.size();) {
                    if (formula_body[index] == '[') {
                        const auto close = formula_body.find(']', index + 1);
                        if (close == std::string::npos) throw std::invalid_argument("invalid formula");
                        index = close + 1;
                        while (index < formula_body.size() && std::isdigit(static_cast<unsigned char>(formula_body[index]))) ++index;
                        continue;
                    }
                    if (formula_body[index] == 'D' || formula_body[index] == 'T') {
                        ++index;
                        while (index < formula_body.size() && std::isdigit(static_cast<unsigned char>(formula_body[index]))) ++index;
                        continue;
                    }
                    if (formula_body[index] < 'A' || formula_body[index] > 'Z') throw std::invalid_argument("invalid formula");
                    const auto symbol_start = index;
                    index++;
                    if (index < formula_body.size() && formula_body[index] >= 'a' && formula_body[index] <= 'z') index++;
                    element_symbols.push_back(formula_body.substr(symbol_start, index - symbol_start));
                    while (index < formula_body.size() && formula_body[index] >= '0' && formula_body[index] <= '9')
                        index++;
                }
                IsoSpec::Iso isotope_model(normalized_formula);
                auto envelope = IsoSpec::FixedEnvelope::FromTotalProb(
                    isotope_model, input.value("probability", 0.999), true, true);
                envelope.sort_by_mass();
                const auto max_peaks = static_cast<std::size_t>(std::clamp(input.value("max_peaks", 12), 2, 64));
                const auto charge = input.value("charge", 0);
                const double ion_offset = static_cast<double>(charge) * 1.007276466621;
                Json masses = Json::array();
                Json probabilities = Json::array();
                Json labels = Json::array();
                struct ExpectedPeak {
                    double mass = 0.0;
                    double probability = 0.0;
                    std::string label;
                };
                std::vector<ExpectedPeak> expected_peaks;
                std::vector<double> isotope_masses;
                std::vector<double> isotope_probabilities;
                int *isotope_numbers = nullptr;
                int *atom_counts = nullptr;
                unsigned int conf_size = 0;
                const auto dimensions = IsoSpec::parse_formula(
                    normalized_formula.c_str(), isotope_masses, isotope_probabilities,
                    &isotope_numbers, &atom_counts, &conf_size, false);
                std::unique_ptr<int[]> isotope_numbers_owner(isotope_numbers);
                std::unique_ptr<int[]> atom_counts_owner(atom_counts);
                for (std::size_t index = 0; index < envelope.confs_no(); ++index) {
                    if (envelope.prob(index) < 1e-5) continue;
                    std::vector<std::string> heavy_isotopes = parsed_formula.fixed_labels;
                    const auto *configuration = envelope.conf(index);
                    std::size_t isotope_offset = 0;
                    for (unsigned int dimension = 0; dimension < dimensions; ++dimension) {
                        for (int isotope = 0; isotope < isotope_numbers[dimension]; ++isotope) {
                            const auto count = configuration[isotope_offset + static_cast<std::size_t>(isotope)];
                            if (isotope == 0 || count <= 0) continue;
                            const auto mass = isotope_masses[isotope_offset + static_cast<std::size_t>(isotope)];
                            const int table_index = detail::nearest_isotope_table_index(mass);
                            const auto label = table_index >= 0
                                ? std::to_string(static_cast<int>(std::llround(IsoSpec::elem_table_massNo[table_index]))) +
                                      IsoSpec::elem_table_symbol[table_index]
                                : element_symbols[dimension];
                            for (int repeat = 0; repeat < count; ++repeat) heavy_isotopes.push_back(label);
                        }
                        isotope_offset += static_cast<std::size_t>(isotope_numbers[dimension]);
                    }
                    const auto label = heavy_isotopes.empty() ? "M" : [&heavy_isotopes]() {
                        std::string combined;
                        for (const auto &isotope : heavy_isotopes) {
                            if (!combined.empty()) combined += "-";
                            combined += isotope;
                        }
                        return combined;
                    }();
                    expected_peaks.push_back({
                        envelope.mass(index) + parsed_formula.fixed_mass_delta + ion_offset,
                        envelope.prob(index),
                        label});
                }
                std::sort(expected_peaks.begin(), expected_peaks.end(),
                          [](const ExpectedPeak &lhs, const ExpectedPeak &rhs) {
                              return lhs.probability > rhs.probability;
                          });
                if (expected_peaks.size() > max_peaks)
                    expected_peaks.resize(max_peaks);
                std::sort(expected_peaks.begin(), expected_peaks.end(),
                          [](const ExpectedPeak &lhs, const ExpectedPeak &rhs) {
                              return lhs.mass < rhs.mass;
                          });
                for (const auto &peak : expected_peaks) {
                    masses.push_back(peak.mass);
                    probabilities.push_back(peak.probability);
                    labels.push_back(peak.label);
                }
                detail::send_http(socket, 200, Json{{"formula", formula}, {"mz", masses}, {"probability", probabilities}, {"labels", labels}});
            }
            else if (method == "GET" && path == "/dependencies")
                detail::send_http(socket, 200, Json{{"dependencies", plugin_runtime_.dependencies()}});
            else if (method == "POST" && path == "/dependencies/install") {
                const auto request = Json::parse(body);
                if (!request.value("allow_network", false))
                    throw std::invalid_argument("dependency installation requires allow_network=true");
                detail::send_http(socket, 200, plugin_runtime_.install_dependencies(request));
            }
            else if (method == "GET" && path == "/plugins/status")
                detail::send_http(socket, 200, plugin_runtime_.status());
            else if (method == "POST" && path == "/plugins/activate") {
                const auto request = Json::parse(body);
                const auto plugin_id = request.value("plugin_id", std::string{});
                if (plugin_id.empty()) throw std::invalid_argument("plugin_id is required");
                auto result = plugin_runtime_.activate(plugin_id, methods_, operations_);
                projects_.set_plugin_snapshot(plugin_runtime_.status());
                result["service_generation"] = result.value("generation", 0);
                detail::send_http(socket, 200, result);
            }
            else if (method == "GET" && route == "/capabilities/index") detail::send_http(socket, 200, capability_index_json());
            else if (method == "GET" && route.rfind("/capabilities/plugins/", 0) == 0 && route.ends_with("/modules")) {
                const auto plugin = detail::percent_decode(route.substr(std::string("/capabilities/plugins/").size(), route.size() - std::string("/capabilities/plugins/").size() - std::string("/modules").size()));
                Json modules = Json::array();
                const auto entries = catalogue::entries_json();
                std::set<std::string> unique;
                if (entries) for (const auto &entry : *entries)
                    if (discoverable_workflow_operation(entry) && entry.value("plugin", "") == plugin)
                        unique.insert(entry.value("module_id", ""));
                for (const auto &module : unique) modules.push_back(module);
                detail::send_http(socket, 200, Json{{"plugin", plugin}, {"modules", modules}});
            }
            else if (method == "GET" && route == "/capabilities/operations") {
                const auto plugin = query_value("plugin");
                if (plugin.empty()) detail::send_http(socket, 400, Json{{"error", "plugin is required"}});
                else detail::send_http(socket, 200, Json{{"operations", capability_operations_json(plugin, query_value("module"), query_value("search"), query_value("include_schema") == "true")} });
            }
            else if (method == "GET" && route.rfind("/capabilities/operations/", 0) == 0) {
                const auto operation_id = detail::percent_decode(route.substr(std::string("/capabilities/operations/").size()));
                const auto entries = catalogue::entries_json();
                bool found = false;
                if (entries) for (const auto &entry : *entries)
                    if (entry.value("kind", "") == "operation" && entry.value("exposed", false) && entry.value("canonical_id", "") == operation_id) {
                        detail::send_http(socket, 200, entry);
                        found = true;
                        break;
                    }
                if (!found) detail::send_http(socket, 404, Json{{"error", "operation not found"}, {"operation", operation_id}});
            }
            else if (method == "GET" && path == "/workflow-demos") detail::send_http(socket, 200, Json{{"workflows", workflow_demos()}});
            else if (method == "GET" && path == "/capabilities") detail::send_http(socket, 200, capabilities_json());
            else if (method == "GET" && path == "/projects") {
                Json result = Json::array(); for (const auto &project : projects_.list()) result.push_back(project); detail::send_http(socket, 200, Json{{"projects", result}});
            } else if (method == "POST" && path == "/projects/file-picker/files") {
#ifdef _WIN32
                const auto input = Json::parse(body);
                std::vector<std::string> extensions;
                for (const auto &extension : input.value("extensions", Json::array())) extensions.push_back(extension.get<std::string>());
                if (extensions.empty()) throw std::invalid_argument("at least one file extension is required");
                detail::send_http(socket, 200, Json{{"paths", detail::pick_files(extensions)}});
#else
                detail::send_http(socket, 501, Json{{"error", "native file picker is only available on Windows"}});
#endif
            } else if (method == "POST" && path == "/projects/file-picker/save-file") {
#ifdef _WIN32
                detail::send_http(socket, 200, Json{{"path", detail::pick_csv_output_file()}});
#else
                detail::send_http(socket, 501, Json{{"error", "native file picker is only available on Windows"}});
#endif
            } else if (method == "POST" && path == "/projects/file-picker/browse") {
                const auto input = Json::parse(body);
                detail::send_http(socket, 200, detail::browse_file_system(input.value("path", std::string{})));
            } else if (method == "POST" && path == "/projects/file-picker/folders") {
#ifdef _WIN32
                detail::send_http(socket, 200, Json{{"paths", detail::pick_folders()}});
#else
                detail::send_http(socket, 501, Json{{"error", "native folder picker is only available on Windows"}});
#endif
            } else if (method == "POST" && path == "/projects/file-picker/paths") {
#ifdef _WIN32
                const auto input = Json::parse(body);
                std::vector<std::string> extensions;
                for (const auto &extension : input.value("extensions", Json::array())) extensions.push_back(extension.get<std::string>());
                if (extensions.empty()) throw std::invalid_argument("at least one file extension is required");
                detail::send_http(socket, 200, Json{{"paths", detail::pick_paths(extensions)}});
#else
                detail::send_http(socket, 501, Json{{"error", "native path picker is only available on Windows"}});
#endif
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow") && !path.ends_with("/workflow/state")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.workflow_definition(session_id));
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/audit")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/audit");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.audit_trail(session_id));
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/configuration")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/configuration");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto configuration = projects_.project_configuration(session_id);
                detail::send_http(socket, 200, Json{
                    {"scheduler_settings", configuration.value("scheduler", Json::object())},
                    {"configuration_revision", configuration.value("configuration_revision", std::int64_t{0})}});
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/configuration")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/configuration");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body);
                const auto saved = projects_.set_project_configuration(session_id,
                    Json{{"configuration_schema_version", 2}, {"scheduler", request.at("scheduler_settings")}},
                    request.at("configuration_revision").get<std::int64_t>());
                detail::send_http(socket, 200, Json{
                    {"scheduler_settings", saved.value("scheduler", Json::object())},
                    {"configuration_revision", saved.value("configuration_revision", std::int64_t{0})}});
            } else if (method == "GET" && route.rfind("/projects/", 0) == 0 && route.ends_with("/scheduler")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/scheduler");
                const auto session_id = detail::percent_decode(route.substr(prefix.size(), route.size() - prefix.size() - suffix.size()));
                std::size_t history_limit = 100;
                std::size_t history_offset = 0;
                try { if (!query_value("history_limit").empty()) history_limit = std::stoull(query_value("history_limit")); }
                catch (...) { throw std::invalid_argument("invalid scheduler history_limit"); }
                try { if (!query_value("history_offset").empty()) history_offset = std::stoull(query_value("history_offset")); }
                catch (...) { throw std::invalid_argument("invalid scheduler history_offset"); }
                if (history_limit == 0 || history_limit > 1000)
                    throw std::invalid_argument("scheduler history_limit must be between 1 and 1000");
                detail::send_http(socket, 200, projects_.scheduler_state(session_id, history_limit, history_offset));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/copy")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/copy");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body);
                detail::send_http(socket, 200, projects_.copy_project(
                    session_id, path_from_utf8(request.at("destination_project_path").get<std::string>())));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/history/clear")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/history/clear");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.clear_workflow_history(session_id));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/cache/clear")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/cache/clear");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.clear_result_cache(session_id));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/clear")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/clear");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto result = projects_.clear_all_results(session_id);
                publish_project_updated(session_id);
                detail::send_http(socket, 200, result);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/node/clear")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/node/clear");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body);
                const auto result = projects_.clear_node_results(session_id, request.value("producer_instance", std::string{}));
                publish_project_updated(session_id);
                detail::send_http(socket, 200, result);
            } else if (method == "POST" && route.rfind("/projects/", 0) == 0 && route.ends_with("/workflow") && !route.ends_with("/workflow/state")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow");
                const auto session_id = detail::percent_decode(route.substr(prefix.size(), route.size() - prefix.size() - suffix.size()));
                const auto saved = projects_.save_workflow(session_id, Json::parse(body),
                    query_value("require_connected_inputs") != "false");
                const auto workflow = saved.value("workflow", Json::object());
                events_.publish(Json{{"type", "workflow.definition_changed"},
                                     {"project", session_id},
                                     {"payload", Json{{"workflow_revision", workflow.value("metadata", Json::object()).value("version", 0)},
                                                       {"definition_revision", workflow.value("metadata", Json::object()).value("definition_revision", 0)},
                                                       {"workflow", workflow}}}});
                detail::send_http(socket, 200, saved);
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/state")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/state");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.workflow_snapshot(session_id));
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.find("/operations/") != std::string::npos && path.ends_with("/state")) {
                const auto prefix = std::string("/projects/");
                const auto marker = std::string("/operations/");
                const auto suffix = std::string("/state");
                const auto marker_position = path.find(marker, prefix.size());
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), marker_position - prefix.size()));
                const auto operation_instance = detail::percent_decode(path.substr(marker_position + marker.size(), path.size() - marker_position - marker.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.operation_snapshot(session_id, operation_instance));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 &&
                       path.find("/operations/") != std::string::npos && path.ends_with("/run")) {
                const auto prefix = std::string("/projects/");
                const auto marker = std::string("/operations/");
                const auto suffix = std::string("/run");
                const auto marker_position = path.find(marker, prefix.size());
                const auto session_id = detail::percent_decode(
                    path.substr(prefix.size(), marker_position - prefix.size()));
                const auto operation_id = detail::percent_decode(path.substr(
                    marker_position + marker.size(),
                    path.size() - marker_position - marker.size() - suffix.size()));
                const auto request = Json::parse(body.empty() ? "{}" : body);
                const auto parameters = request.value("parameters", Json::object());
                const auto operation_instance = request.value("operation_instance", operation_id);
                const auto inputs = request.value("inputs", Json(nullptr));
                const auto accepted = projects_.start_operation(
                    session_id, operation_id, parameters, operation_instance, inputs, request.value("scope", Json(nullptr)));
                detail::send_http(socket, 202, accepted);
            } else if (method == "GET" && route.rfind("/projects/", 0) == 0 && route.ends_with("/workflow/events")) {
                            const auto prefix = std::string("/projects/");
                            const auto suffix = std::string("/workflow/events");
                            const auto session_id = detail::percent_decode(route.substr(prefix.size(), route.size() - prefix.size() - suffix.size()));
                std::uint64_t after = 0;
                std::size_t limit = 2000;
                try { if (!query_value("after").empty()) after = std::stoull(query_value("after")); } catch (...) { throw std::invalid_argument("invalid event history cursor"); }
                try { if (!query_value("limit").empty()) limit = std::stoull(query_value("limit")); } catch (...) { throw std::invalid_argument("invalid event history limit"); }
                detail::send_http(socket, 200, events_.history(session_id, after, limit));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/query")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/query");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.result_query(session_id, Json::parse(body)));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/trace")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/trace");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.result_trace(session_id, Json::parse(body)));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/data")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/data");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.result_data(session_id, Json::parse(body)));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/inputs")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/inputs");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body);
                detail::send_http(socket, 200,
                                  projects_.resolve_workflow_inputs(session_id,
                                                                    request.value("operation_id", std::string{})));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/cache/lookup")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/cache/lookup");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, projects_.result_cache_lookup(session_id, Json::parse(body)));
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/data-proxy")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/data-proxy");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto envelope = data_proxy::Envelope::from_json(Json::parse(body));
                try {
                    detail::send_http(socket, 200, projects_.data_proxy(session_id, envelope));
                } catch (const std::exception &error) {
                    detail::send_http(socket, 200,
                                      data_proxy::failure(envelope, "service.data_proxy", error.what()).to_json());
                }
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200, Json{{"results", projects_.result_inventory(session_id)}});
            } else if (method == "GET" && path.rfind("/projects/", 0) == 0 && path.ends_with("/results/current")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/results/current");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                detail::send_http(socket, 200,
                                  Json{{"results", projects_.current_result_inventory(session_id)}},
                                  "results/current", session_id);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/validate")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/validate");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body);
                const auto validation = projects_.validate_workflow(
                    session_id, request.contains("workflow") ? request.at("workflow") : Json(nullptr));
                detail::send_http(socket, 200, validation);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/run")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/run");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto request = Json::parse(body.empty() ? "{}" : body);
                const auto state = projects_.start_workflow(
                    session_id, request.value("execution_mode", std::string{"detailed"}));
                auto response = projects_.workflow_snapshot(session_id);
                response["state"] = state;
                events_.publish(Json{{"type", "workflow.started"}, {"project", session_id},
                                     {"payload", Json{{"message", "Workflow execution started."},
                                                       {"launch_id", response.value("progress", Json::object()).value("launch_id", std::string{})}}}});
                detail::send_http(socket, 202, response);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/workflow/cancel")) {
                const auto prefix = std::string("/projects/");
                const auto suffix = std::string("/workflow/cancel");
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
                const auto state = projects_.cancel_workflow(session_id);
                events_.publish(Json{{"type", "workflow.cancellation_requested"}, {"project", session_id},
                                                     {"payload", Json{{"message", "Workflow cancellation requested."}}}});
                auto response = projects_.workflow_snapshot(session_id);
                response["state"] = state;
                detail::send_http(socket, 200, response);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.ends_with("/cancel") && path.find("/operations/") != std::string::npos) {
                const auto prefix = std::string("/projects/");
                const auto marker = std::string("/operations/");
                const auto suffix = std::string("/cancel");
                const auto marker_position = path.find(marker, prefix.size());
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), marker_position - prefix.size()));
                const auto operation_instance = detail::percent_decode(path.substr(marker_position + marker.size(), path.size() - marker_position - marker.size() - suffix.size()));
                const auto state = projects_.cancel_operation(session_id, operation_instance);
                events_.publish(Json{{"type", "operation.cancellation_requested"}, {"project", session_id},
                                     {"operation_id", operation_instance},
                                     {"payload", Json{{"message", "Operation cancellation requested."}}}});
                auto response = projects_.operation_snapshot(session_id, operation_instance);
                response["state"] = state;
                detail::send_http(socket, 200, response);
            } else if (method == "POST" && path.rfind("/projects/", 0) == 0 && path.find("/operations/") != std::string::npos) {
                const auto prefix = std::string("/projects/");
                const auto marker = std::string("/operations/");
                const auto marker_position = path.find(marker, prefix.size());
                const auto session_id = detail::percent_decode(path.substr(prefix.size(), marker_position - prefix.size()));
                const auto operation_id = detail::percent_decode(path.substr(marker_position + marker.size()));
                const auto request = Json::parse(body);
                const auto parameters = request.contains("parameters")
                    ? request.at("parameters")
                    : request;
                const auto operation_instance = request.value("operation_instance", operation_id);
                const auto inputs = request.value("inputs", Json(nullptr));
                events_.publish(Json{{"type", "operation.started"}, {"project", session_id},
                                     {"operation_id", operation_id},
                                     {"payload", Json{{"operation_instance", operation_instance},
                                                      {"message", "Operation execution started."}}}});
                Json result;
                try {
                    result = projects_.run_operation(session_id, operation_id, parameters, operation_instance, inputs,
                                                     {}, request.value("scope", Json(nullptr)));
                } catch (const std::exception &error) {
                    events_.publish(Json{{"type", "operation.failed"}, {"project", session_id},
                                         {"operation_id", operation_id},
                                         {"payload", Json{{"operation_instance", operation_instance},
                                                          {"message", error.what()}}}});
                    throw;
                }
                // Operations may legitimately return an array of published artifacts.
                // Only object results can carry the optional cache_hit flag.
                const bool cache_hit = result.is_object() && result.value("cache_hit", false);
                Json event_payload{{"operation_instance", operation_instance}, {"message", cache_hit
                                         ? "Operation reused cached artifacts; execution skipped."
                                         : "Operation execution completed."}, {"cache_hit", cache_hit}};
                if (result.is_object() && result.contains("variable_binding")) {
                    const auto &binding = result.at("variable_binding");
                    event_payload["variable_output"] = true;
                    event_payload["scope_path"] = binding.at("scope_path");
                    event_payload["output_result_ids"] = binding.at("output_result_ids");
                }
                events_.publish(Json{{"type", "operation.completed"}, {"project", session_id},
                                     {"operation_id", operation_id},
                                     {"payload", event_payload}});
                detail::send_http(socket, 200, Json{{"session_id", session_id}, {"operation_id", operation_id}, {"result", result}});
            } else if (method == "DELETE" && path.rfind("/projects/", 0) == 0) {
                const auto session_id = detail::percent_decode(path.substr(std::string("/projects/").size()));
                if (session_id.empty()) throw std::invalid_argument("project session ID is required");
                const auto project = projects_.close(session_id);
                events_.publish(Json{{"type", "project.closed"}, {"project", project}});
                detail::send_http(socket, 200, project);
            } else if (method == "POST" && path == "/projects") {
                const auto input = Json::parse(body);
                const auto layout = ProjectLayout::from_container(
                    path_from_utf8(input.at("project_path").get<std::string>()));
                ProjectOptions options;
                options.database_path = layout.database();
                options.workflow_metadata = input.value("workflow_metadata", ProjectOptions{}.workflow_metadata);
                const auto session_id = input.at("session_id").get<std::string>();
                const auto project = input.value("mode", "create") == "open"
                                         ? projects_.open(session_id, options)
                                         : projects_.create(session_id, options);
                const auto event_type = input.value("mode", "create") == "open" ? "project.opened" : "project.created";
                Json response = project;
                response["initialization"] = project_initialization_json(project.plugins);
                events_.publish(Json{{"type", event_type}, {"project", response}});
                detail::send_http(socket, 201, response);
            } else if (method == "GET" && path == "/")
                detail::send_http(socket, 404, Json{{"error", "application assets not found"},
                                                     {"hint", "Run streamfind-app from a packaged distribution, or start the frontend development server."}});
            else detail::send_http(socket, 404, Json{{"error", "endpoint not found"}});
        }
    } catch (const WorkflowRevisionConflict &error) {
        try {
            detail::send_http(socket, 409, Json{{"error", error.what()},
                                                {"code", "workflow_revision_conflict"},
                                                {"expected_revision", error.expected()},
                                                {"current_revision", error.current()}});
        } catch (...) {}
    } catch (const ProjectConfigurationRevisionConflict &error) {
        try {
            detail::send_http(socket, 409, Json{{"error", error.what()},
                                                {"code", "project_configuration_revision_conflict"},
                                                {"expected_revision", error.expected()},
                                                {"current_revision", error.current()}});
        } catch (...) {}
    } catch (const std::exception &error) { try { detail::send_http(socket, 400, Json{{"error", error.what()}}); } catch (...) {} }
    detail::close_socket(socket);
}

void ServiceServer::run() {
    const auto listener = static_cast<std::intptr_t>(::socket(AF_INET, SOCK_STREAM, 0));
    if (listener == -1) throw std::runtime_error("unable to create service socket");
    listener_.store(listener);
    int reuse = 1;
    setsockopt(static_cast<streamfind_socket_t>(listener), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(port_);
    if (bind(static_cast<streamfind_socket_t>(listener), reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0 || listen(static_cast<streamfind_socket_t>(listener), 16) < 0) {
        detail::close_socket(listener);
        listener_.store(-1);
        throw std::runtime_error("unable to bind service socket");
    }
    while (!stopping_) {
        sockaddr_in client{};
#ifdef _WIN32
        int length = sizeof(client); const auto client_socket = ::accept(static_cast<SOCKET>(listener), reinterpret_cast<sockaddr *>(&client), &length);
#else
        socklen_t length = sizeof(client); const auto client_socket = ::accept(static_cast<int>(listener), reinterpret_cast<sockaddr *>(&client), &length);
#endif
        if (client_socket == static_cast<streamfind_socket_t>(-1)) { if (!stopping_) continue; break; }
        std::thread(&ServiceServer::handle_client, this, static_cast<std::intptr_t>(client_socket)).detach();
    }
    detail::close_socket(listener);
    listener_.store(-1);
}

}  // namespace streamfind::service
