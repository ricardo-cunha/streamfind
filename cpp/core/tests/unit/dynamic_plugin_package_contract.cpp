#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>

#include "streamfind/sdk/dynamic_plugin_manager.hpp"

namespace streamfind::stage9_test {

void report_error(const char *, uint32_t, void *) {}

void *allocate(uint64_t size, uint64_t, void *) {
    return std::malloc(static_cast<std::size_t>(size));
}

void deallocate(void *pointer, uint64_t, uint64_t, void *) {
    std::free(pointer);
}

}  // namespace streamfind::stage9_test

int main() {
    auto plugin = streamfind::sdk::load_dynamic_plugin_package(
        std::filesystem::path(STREAMFIND_STAGE9_PACKAGE_DIR));
    if (!plugin.loaded || plugin.manifest.plugin_id != "stage9.fixture") {
        return 1;
    }

    streamfind_plugin_host_api host{};
    host.struct_size = sizeof(host);
    host.abi_major = STREAMFIND_PLUGIN_ABI_MAJOR;
    host.abi_minor = STREAMFIND_PLUGIN_ABI_MINOR;
    host.report_error = &streamfind::stage9_test::report_error;
    host.allocate = &streamfind::stage9_test::allocate;
    host.deallocate = &streamfind::stage9_test::deallocate;

    if (streamfind::sdk::register_dynamic_plugin(plugin, host) != STREAMFIND_PLUGIN_OK) {
        return 2;
    }

    streamfind::MethodRegistry methods;
    streamfind::OperationRegistry operations;
    streamfind::sdk::register_dynamic_plugin_capabilities(
        plugin,
        streamfind::Json::array({streamfind::Json{
            {"kind", "operation"},
            {"canonical_id", "stage9.ping"},
            {"label", "Ping"},
            {"definition", "A dynamic plugin ping operation."},
            {"plugin", "stage9"},
            {"executable", true},
            {"operation_version", "2"},
            {"cacheable", false},
            {"execution_effect", "external_write"},
            {"retry_safety", "reconcile_uncertain"},
            {"parameters", streamfind::Json::array()},
            {"output_ports", streamfind::Json::array()},
            {"effects", streamfind::Json{{"reads", streamfind::Json::array()},
                                           {"writes", streamfind::Json::array()}}}}}),
        methods, operations);
    const auto *ping = operations.find("stage9.ping");
    if (ping == nullptr || ping->definition().version != "2" || ping->definition().cacheable ||
        ping->definition().execution_effect != "external_write" ||
        ping->definition().retry_safety != "reconcile_uncertain") {
        return 3;
    }
    const auto ping_json = ping->to_json();
    if (ping_json.value("execution_effect", std::string{}) != "external_write" ||
        ping_json.value("retry_safety", std::string{}) != "reconcile_uncertain" ||
        ping_json.value("cacheable", true)) {
        return 8;
    }

    streamfind::OperationDefinition invalid_effect;
    invalid_effect.id = "stage9.invalid_effect";
    invalid_effect.execution_effect = "unclassified-effect";
    bool invalid_effect_rejected = false;
    try {
        streamfind::Operation rejected(std::move(invalid_effect));
    } catch (const std::exception &) {
        invalid_effect_rejected = true;
    }
    if (!invalid_effect_rejected) return 9;

    streamfind::OperationDefinition cached_write;
    cached_write.id = "stage9.cached_write";
    cached_write.execution_effect = "external_write";
    bool cached_write_rejected = false;
    try {
        streamfind::Operation rejected(std::move(cached_write));
    } catch (const std::exception &) {
        cached_write_rejected = true;
    }
    if (!cached_write_rejected) return 10;
    if (plugin.plugin.invoke == nullptr || plugin.plugin.release_buffer == nullptr) {
        return 4;
    }

    streamfind_plugin_buffer response{};
    const std::string request = R"({"action":"ping"})";
    if (plugin.plugin.invoke(nullptr, request.data(), static_cast<uint32_t>(request.size()),
                             &response, plugin.plugin.user_data) != STREAMFIND_PLUGIN_OK) {
        return 5;
    }
    const std::string body(response.data, response.size);
    if (body.find("stage9.fixture") == std::string::npos) {
        return 6;
    }
    plugin.plugin.release_buffer(&response, plugin.plugin.user_data);
    if (response.data != nullptr || response.size != 0) {
        return 7;
    }
    return 0;
}
