#pragma once

#include "streamfind/service/service_protocol.hpp"
#include "streamfind/service/result_store.hpp"
#include "streamfind/service/scheduler_dispatch.hpp"
#include "streamfind/service/worker_supervisor.hpp"
#include "streamfind/data_proxy_protocol.hpp"

#include <memory>
#include <filesystem>
#include <mutex>
#include <condition_variable>
#include <set>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <functional>
#include <deque>
#include <stdexcept>

namespace streamfind::service {

class WorkflowRevisionConflict final : public std::runtime_error {
public:
    WorkflowRevisionConflict(int expected, int current)
        : std::runtime_error("workflow definition revision conflict: expected " +
                             std::to_string(expected) + ", current revision is " +
                             std::to_string(current) + "; reload before saving"),
          expected_(expected), current_(current) {}
    int expected() const noexcept { return expected_; }
    int current() const noexcept { return current_; }
private:
    int expected_;
    int current_;
};

class ProjectConfigurationRevisionConflict final : public std::runtime_error {
public:
    ProjectConfigurationRevisionConflict(std::int64_t expected, std::int64_t current)
        : std::runtime_error("project configuration revision conflict: expected " +
                             std::to_string(expected) + ", current revision is " +
                             std::to_string(current) + "; reload before saving"),
          expected_(expected), current_(current) {}
    std::int64_t expected() const noexcept { return expected_; }
    std::int64_t current() const noexcept { return current_; }
private:
    std::int64_t expected_;
    std::int64_t current_;
};

class ProjectRuntimeManager {
public:
    static constexpr const char *kWorkflowIdle = "idle";
    struct SchedulerHooks {
        std::function<std::string()> utc_now;
        std::function<void(const std::string &, const Json &)> launch;
    };
    explicit ProjectRuntimeManager(OperationRegistry &operations,
                                   std::filesystem::path configuration_path = {},
                                   std::uint16_t service_port = 0,
                                   SchedulerHooks scheduler_hooks = {})
        : operations_(&operations), configuration_path_(std::move(configuration_path)),
          service_port_(service_port), scheduler_hooks_(std::move(scheduler_hooks)) {
        scheduler_worker_ = std::thread([this] { scheduler_loop(); });
    }
    ~ProjectRuntimeManager();
    ProjectRuntimeManager(const ProjectRuntimeManager &) = delete;
    ProjectRuntimeManager &operator=(const ProjectRuntimeManager &) = delete;

    ProjectSessionDto create(const std::string &session_id, const ProjectOptions &options);
    ProjectSessionDto open(const std::string &session_id, const ProjectOptions &options);
    ProjectSessionDto close(const std::string &session_id);
    Json workflow_definition(const std::string &session_id) const;
    Json project_configuration(const std::string &session_id) const;
    Json set_project_configuration(const std::string &session_id, const Json &configuration,
                                   std::int64_t expected_revision);
    Json scheduler_state(const std::string &session_id, std::size_t history_limit = 100,
                         std::size_t history_offset = 0) const;
    Json audit_trail(const std::string &session_id) const;
    Json copy_project(const std::string &session_id, const std::filesystem::path &destination_project_path);
    Json resolve_workflow_inputs(const std::string &session_id, const std::string &operation_id,
                                 const Json &current_results = Json::object()) const;
    /// Resolve a saved node in a selected function and loop scope.
    Json resolve_scoped_operation(const std::string &session_id, const std::string &operation_id,
                                  const std::string &node_id, const Json &scope,
                                  std::string &runtime_id, std::string &runtime_path,
                                  std::string &node_number, Json &node_parameters) const;
    Json validate_workflow(const std::string &session_id, const Json &definition) const;
    Json save_workflow(const std::string &session_id, const Json &definition,
                       bool require_connected_inputs = true);
    Json clear_workflow_history(const std::string &session_id);
    Json clear_result_cache(const std::string &session_id);
    Json clear_all_results(const std::string &session_id);
    Json clear_node_results(const std::string &session_id, const std::string &producer_instance);
    Json workflow_snapshot(const std::string &session_id) const;
    Json health_snapshot() const;
    Json result_inventory(const std::string &session_id) const;
    Json current_result_inventory(const std::string &session_id) const;
    Json result_query(const std::string &session_id, const Json &request) const;
    Json result_trace(const std::string &session_id, const Json &request) const;
    Json result_data(const std::string &session_id, const Json &request) const;
    Json data_proxy(const std::string &session_id, const data_proxy::Envelope &request) const;
    Json result_cache_lookup(const std::string &session_id, const Json &request) const;
    std::string set_workflow_state(const std::string &session_id, const std::string &state);
    std::string start_workflow(const std::string &session_id,
                               const std::string &execution_mode = "detailed",
                               const Json &admission_context = Json::object());
    std::string cancel_workflow(const std::string &session_id);
    std::string cancel_operation(const std::string &session_id, const std::string &operation_instance);
    Json operation_snapshot(const std::string &session_id, const std::string &operation_instance) const;
    Json start_operation(const std::string &session_id, const std::string &operation_id,
                         const Json &parameters, const std::string &operation_instance = {},
                         const Json &inputs = Json(nullptr), const Json &scope = Json(nullptr));
    Json run_operation(const std::string &session_id, const std::string &operation_id,
                       const Json &parameters, const std::string &operation_instance = {},
                       const Json &inputs = Json(nullptr),
                       std::shared_ptr<std::atomic_bool> cancellation = {}, const Json &scope = Json(nullptr));
    std::vector<ProjectSessionDto> list() const;
    bool contains(const std::string &session_id) const;
    void set_operation_log_callback(std::function<void(const std::string &, std::string_view, std::string_view)> callback);
    void set_operation_event_callback(std::function<void(const std::string &, std::string_view, std::string_view, const Json &)> callback);
    void set_plugin_snapshot(const Json &snapshot);

private:
    ProjectSessionDto describe(const std::string &session_id, const Project &project) const;
    Json resolve_workflow_inputs(const std::string &session_id, const Workflow &execution_workflow,
                                 const std::string &operation_id,
                                 const Json &current_results, bool current_revision_only = false) const;
    static std::filesystem::path canonical_database_path(const std::filesystem::path &path);
    void ensure_database_is_not_open(const std::filesystem::path &path) const;
    void abort_worker_output_leases(const std::string &session_id, const std::string &run_id) noexcept;
    void scheduler_loop();
    mutable std::mutex mutex_;
    // Publication and failed-run cleanup must finish before either can discard
    // a lease. Acquire this before mutex_ and release mutex_ during filesystem IO.
    mutable std::mutex publication_mutex_;
    std::condition_variable scheduler_condition_;
    std::thread scheduler_worker_;
    bool scheduler_stopping_{false};
    std::string scheduler_dispatch_cursor_;
    static constexpr std::size_t kSchedulerDispatchBatchSize = 32;
    // Result file queries may outlive the session-map lookup. Keep result
    // cache access independent so immutable file reads never hold mutex_.
    mutable std::mutex result_cache_mutex_;
    std::unordered_map<std::string, std::shared_ptr<void>> project_folder_locks_;
    std::unordered_map<std::string, std::shared_ptr<Project>> projects_;
    std::unordered_map<std::string, Workflow> workflow_definitions_;
    std::unordered_map<std::string, std::string> workflow_states_;
    std::unordered_map<std::string, std::thread> workflow_workers_;
    std::unordered_map<std::string, std::thread> operation_workers_;
    std::unordered_map<std::string, Json> operation_runs_;
    std::unordered_map<std::string, std::shared_ptr<std::atomic_bool>> workflow_cancellations_;
    std::unordered_map<std::string, std::shared_ptr<std::atomic_bool>> operation_cancellations_;
    std::unordered_map<std::string, std::shared_ptr<WorkerProcess>> active_workers_;
    std::unordered_map<std::string, std::string> active_worker_run_ids_;
    std::unordered_map<std::string, Json> workflow_progress_;
    std::unordered_map<std::string, std::string> workflow_execution_modes_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::size_t>> workflow_operation_steps_;
    OperationRegistry *operations_;
    std::filesystem::path configuration_path_;
    std::uint16_t service_port_{0};
    SchedulerHooks scheduler_hooks_;
    mutable std::unordered_map<std::string, ResultLease> data_proxy_leases_;
    mutable std::unordered_map<std::string, Json> decoded_trace_cache_;
    Json plugin_snapshot_ = Json{{"generation", 0}, {"plugins", Json::array()}};
    mutable std::deque<std::string> decoded_trace_cache_order_;
    mutable std::size_t decoded_trace_cache_bytes_{0};
    static constexpr std::size_t kDecodedTraceCacheBytes = 32 * 1024 * 1024;
    static constexpr std::size_t kDecodedTraceCacheEntries = 128;
    void clear_decoded_trace_cache_locked() const noexcept {
        decoded_trace_cache_.clear();
        decoded_trace_cache_order_.clear();
        decoded_trace_cache_bytes_ = 0;
    }
    std::function<void(const std::string &, std::string_view, std::string_view)> operation_log_callback_;
    std::function<void(const std::string &, std::string_view, std::string_view, const Json &)> operation_event_callback_;
};

}  // namespace streamfind::service
