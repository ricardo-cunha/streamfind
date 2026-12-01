#pragma once

#include "streamfind/export.hpp"
#include "streamfind/project.hpp"
#include <filesystem>
#include <functional>

namespace streamfind::mcp {

STREAMFIND_CORE_API const OperationRegistry &operations();

class STREAMFIND_CORE_API Session {
public:
    using DevelopmentInvoker = std::function<Json(const std::string &, const Json &)>;
    using ServiceEnsurer = std::function<Json()>;
    explicit Session(const OperationRegistry &operations = mcp::operations(),
                     std::filesystem::path worker_executable = {},
                     std::filesystem::path worker_configuration = {},
                     DevelopmentInvoker development_invoker = {},
                     ServiceEnsurer service_ensurer = {});
    Json handle(const Json &request);

private:
    const OperationRegistry &operations_;
    std::filesystem::path worker_executable_;
    std::filesystem::path worker_configuration_;
    DevelopmentInvoker development_invoker_;
    ServiceEnsurer service_ensurer_;
    Json project_ = Json::object();

};

/** @brief Handle one MCP JSON-RPC request. */
STREAMFIND_CORE_API Json handle(const Json &request,
                                const OperationRegistry &operations = mcp::operations());

}
