#include "streamfind/service/project_runtime_manager.hpp"
#include "streamfind/execution_timing.hpp"
#include "streamfind/service/result_timing_log.hpp"
#include "streamfind/plugin_configuration.hpp"
#include "streamfind/plugin_lockfile.hpp"
#include "streamfind/plugin_registry.hpp"
#include "streamfind/service/worker_handle_broker.hpp"
#include "streamfind/fingerprint.hpp"
#include "streamfind/project_layout.hpp"
#include "streamfind/service_configuration.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <chrono>
#include <iterator>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <cstdlib>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <arrow/io/file.h>
#include <arrow/ipc/api.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace streamfind::service {

namespace lockfile_detail {

std::filesystem::path configured_registry_path(const std::filesystem::path &configuration_path) {
    if (!configuration_path.empty()) {
        const auto configuration = load_plugin_configuration_file(configuration_path);
        if (configuration.valid && !configuration.configuration.registry_path.empty())
            return configuration.configuration.registry_path;
    }
    if (const auto *home = std::getenv("STREAMFIND_HOME"); home != nullptr && *home)
        return std::filesystem::path(home) / "extensions" / "registry.json";
    return {};
}

void enforce_project_plugin_lockfile(const std::filesystem::path &container,
                                     const std::filesystem::path &configuration_path) {
    const auto lock_path = container / "project.extensions.lock.json";
    if (!std::filesystem::exists(lock_path)) return;
    const auto lock = load_plugin_lockfile(lock_path);
    if (!lock.valid) throw std::runtime_error(lock.diagnostics);
    const auto registry_path = configured_registry_path(configuration_path);
    if (registry_path.empty() || !std::filesystem::exists(registry_path))
        throw std::runtime_error("project plugin lockfile requires an installed plugin registry: " + lock_path.string());
    const auto registry = load_plugin_registry(registry_path);
    if (!registry.valid) throw std::runtime_error(registry.diagnostics);
    validate_plugin_lockfile_against_registry(lock.lockfile, registry.registry);
}

}  // namespace lockfile_detail

namespace detail {

std::string json_string_or(const Json &value, const char *key, std::string fallback = {}) {
    const auto field = value.find(key);
    return field != value.end() && field->is_string()
        ? field->get<std::string>() : std::move(fallback);
}

class ProjectFolderLock {
public:
    explicit ProjectFolderLock(const std::filesystem::path &container) {
        const auto path = container / ".streamfind.lock";
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Project folder is already open by another streamfind service: " + path.string());
#else
        descriptor_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0600);
        if (descriptor_ < 0 || flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
            if (descriptor_ >= 0) ::close(descriptor_);
            descriptor_ = -1;
            throw std::runtime_error("Project folder is already open by another streamfind service: " + path.string());
        }
#endif
    }
    ~ProjectFolderLock() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#else
        if (descriptor_ >= 0) {
            flock(descriptor_, LOCK_UN);
            ::close(descriptor_);
        }
#endif
    }
    ProjectFolderLock(const ProjectFolderLock &) = delete;
    ProjectFolderLock &operator=(const ProjectFolderLock &) = delete;
private:
#ifdef _WIN32
    HANDLE handle_{INVALID_HANDLE_VALUE};
#else
    int descriptor_{-1};
#endif
};

std::shared_ptr<ProjectFolderLock> lock_project_folder(const std::filesystem::path &container) {
    return std::make_shared<ProjectFolderLock>(container);
}

std::uint64_t configured_worker_memory_limit_mb(const std::filesystem::path &configuration_path) {
    return load_service_configuration(configuration_path).worker_memory_limit_mb;
}

Json workflow_without_layout_and_metadata(Json workflow) {
    workflow.erase("metadata");
    for (auto &operation : workflow["operations"]) operation.erase("position");
    return workflow;
}

std::string create_data_proxy_lease_id() {
    static std::atomic_uint64_t sequence{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream output;
    output << "lease-" << std::hex << now << '-' << sequence.fetch_add(1, std::memory_order_relaxed);
    return output.str();
}

std::string create_operation_run_id() {
    static std::atomic_uint64_t sequence{0};
    const auto now = std::chrono::system_clock::now().time_since_epoch().count();
    std::ostringstream output;
    output << "operation-run-" << std::hex << now << '-'
           << sequence.fetch_add(1, std::memory_order_relaxed);
    return output.str();
}

std::string discard_failed_worker_results(const std::filesystem::path &database_path,
                                         const std::string &run_id) noexcept {
    try {
        ResultStore(database_path).remove_published_results_for_run(run_id);
        return {};
    } catch (const std::exception &error) {
        return error.what();
    } catch (...) {
        return "unknown result-store cleanup failure";
    }
}

std::string append_cleanup_diagnostic(std::string message, const std::string &cleanup_error) {
    if (!cleanup_error.empty())
        message += "; failed to remove partial outputs from the failed worker run: " + cleanup_error;
    return message;
}

int duplicate_arrow_output_descriptor(std::intptr_t native_handle) {
#ifdef _WIN32
    HANDLE duplicate = INVALID_HANDLE_VALUE;
    if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(native_handle),
                         GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
        throw std::runtime_error("cannot duplicate result output handle for service Arrow query");
    const auto descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(duplicate), _O_BINARY);
    if (descriptor < 0) {
        CloseHandle(duplicate);
        throw std::runtime_error("cannot adapt result output handle for service Arrow query");
    }
    return descriptor;
#else
    const auto descriptor = ::dup(static_cast<int>(native_handle));
    if (descriptor < 0)
        throw std::runtime_error("cannot duplicate result output handle for service Arrow query");
    return descriptor;
#endif
}

Json stable_result_cache_identity(const Json &descriptor) {
    const auto producer_key = json_string_or(descriptor, "computation_key");
    if (descriptor.value("cacheable", false) && !producer_key.empty()) {
        return Json{
            {"$producer_computation_key", producer_key},
            {"output_port_id", json_string_or(descriptor, "output_port_id",
                json_string_or(descriptor, "contract_id"))},
            {"representation", descriptor.value("representation",
                descriptor.value("kind", std::string{}))},
            {"format", json_string_or(descriptor, "format")}};
    }

    const auto digest = json_string_or(descriptor, "payload_digest");
    if (digest.empty() || json_string_or(descriptor, "state") != "published")
        return descriptor;

    return Json{
        {"$result_content_digest", digest},
        {"payload_size", descriptor.value("payload_size", std::uintmax_t{0})},
        {"format", json_string_or(descriptor, "format")},
        {"representation", descriptor.value("representation",
            descriptor.value("kind", std::string{}))},
        {"contract_id", json_string_or(descriptor, "contract_id")}};
}

Json stable_cache_value(const Json &value, const ResultStore &store) {
    if (value.is_array()) {
        Json normalized = Json::array();
        for (const auto &item : value) normalized.push_back(stable_cache_value(item, store));
        return normalized;
    }
    if (!value.is_object()) return value;

    const auto result_ref = value.find("$result_ref");
    if (result_ref != value.end() && result_ref->is_string()) {
        try {
            return stable_result_cache_identity(store.describe_result(result_ref->get<std::string>()));
        } catch (...) {
            // Keep unresolved references identity-sensitive; never let an
            // unavailable result become a cache hit through an empty digest.
            return value;
        }
    }

    if (value.contains("result_id") && value.contains("payload_digest") &&
        value.value("state", std::string{}) == "published")
        return stable_result_cache_identity(value);

    Json normalized = Json::object();
    for (const auto &[key, item] : value.items())
        normalized[key] = stable_cache_value(item, store);
    return normalized;
}

std::int64_t unix_time_milliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

Json require_typed_trace_array(const Json &value) {
    if (!value.is_array())
        throw std::invalid_argument("typed trace result column must be an array; regenerate this result");
    return value;
}

}  // namespace detail

ProjectRuntimeManager::~ProjectRuntimeManager() {
    {
        std::lock_guard lock(mutex_);
        scheduler_stopping_ = true;
    }
    scheduler_condition_.notify_all();
    if (scheduler_worker_.joinable()) scheduler_worker_.join();
    std::vector<std::shared_ptr<WorkerProcess>> workers;
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(mutex_);
        for (auto &[session_id, worker] : active_workers_) {
            static_cast<void>(session_id);
            if (worker) workers.push_back(worker);
        }
        for (auto &[session_id, cancellation] : workflow_cancellations_) {
            static_cast<void>(session_id);
            if (cancellation) cancellation->store(true);
        }
        for (auto &[session_id, worker] : workflow_workers_) {
            static_cast<void>(session_id);
            threads.push_back(std::move(worker));
        }
        workflow_workers_.clear();
        for (auto &[session_id, worker] : operation_workers_) {
            static_cast<void>(session_id);
            threads.push_back(std::move(worker));
        }
        operation_workers_.clear();
    }
    for (const auto &worker : workers) if (worker) worker->cancel();
    for (auto &thread : threads) if (thread.joinable()) thread.join();
}

void ProjectRuntimeManager::scheduler_loop() {
    for (;;) {
        struct ProjectSnapshot {
            std::string session_id;
            std::shared_ptr<Project> project;
            std::shared_ptr<void> folder_lock;
        };
        const bool timing_enabled = detail::result_timing_log_enabled();
        std::vector<ProjectSnapshot> snapshots;
        double manager_lock_wait_ms = 0.0;
        {
            const auto lock_started = timing_enabled ? std::chrono::steady_clock::now() :
                std::chrono::steady_clock::time_point{};
            std::unique_lock lock(mutex_);
            if (timing_enabled)
                manager_lock_wait_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - lock_started).count();
            if (scheduler_condition_.wait_for(lock, std::chrono::seconds(1), [this] { return scheduler_stopping_; }))
                return;
            snapshots.reserve(projects_.size());
            for (const auto &[session_id, project] : projects_) {
                const auto folder_lock = project_folder_locks_.find(session_id);
                snapshots.push_back(ProjectSnapshot{
                    session_id, project,
                    folder_lock == project_folder_locks_.end() ? std::shared_ptr<void>{} : folder_lock->second});
            }
        }

        const auto scan_started = timing_enabled ? std::chrono::steady_clock::now() :
            std::chrono::steady_clock::time_point{};
        std::vector<std::pair<std::string, Json>> due;
        Json project_timings = Json::array();
        for (const auto &snapshot : snapshots) {
            const auto project_started = timing_enabled ? std::chrono::steady_clock::now() :
                std::chrono::steady_clock::time_point{};
            std::size_t due_count = 0;
            try {
                const auto now = scheduler_hooks_.utc_now ? scheduler_hooks_.utc_now() : std::string{};
                const auto occurrences = snapshot.project->collect_due_schedule_occurrences(now);
                due_count = occurrences.size();
                for (const auto &occurrence : occurrences)
                    due.emplace_back(snapshot.session_id, occurrence);
            } catch (const std::exception &error) {
                std::clog << "scheduler coordinator could not inspect project " << snapshot.session_id
                          << ": " << error.what() << '\n';
            } catch (...) {
                std::clog << "scheduler coordinator could not inspect project " << snapshot.session_id
                          << ": unknown error\n";
            }
            if (timing_enabled)
                project_timings.push_back(Json{
                    {"session_id", snapshot.session_id}, {"elapsed_ms", std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - project_started).count()}, {"due_count", due_count}});
            static_cast<void>(snapshot.folder_lock);
        }
        if (timing_enabled)
            detail::append_result_timing_log(Json{
                {"event", "scheduler_project_scan"}, {"project_count", snapshots.size()},
                {"manager_lock_wait_ms", manager_lock_wait_ms},
                {"project_scans", std::move(project_timings)},
                {"scan_ms", std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - scan_started).count()}});
        auto dispatch_batch = scheduler_detail::fair_dispatch_batch(
            std::move(due), scheduler_dispatch_cursor_, kSchedulerDispatchBatchSize,
            [](const auto &request) -> const std::string & { return request.first; });
        for (const auto &[session_id, occurrence] : dispatch_batch) {
            scheduler_dispatch_cursor_ = session_id;
            try {
                if (scheduler_hooks_.launch) scheduler_hooks_.launch(session_id, occurrence);
                else start_workflow(session_id,
                    occurrence.value("execution_mode", std::string{"detailed"}), occurrence);
            } catch (const std::exception &error) {
                const std::string message = error.what();
                const bool busy = message.find("already running") != std::string::npos ||
                    message.find("already owns this project") != std::string::npos;
                if (busy) continue;
                try {
                    std::lock_guard lock(mutex_);
                    const auto project = projects_.find(session_id);
                    if (project != projects_.end()) {
                        project->second->resolve_schedule_admission(
                            occurrence.at("schedule_id").get<std::string>(),
                            occurrence.at("schedule_generation").get<std::int64_t>(),
                            occurrence.at("occurrence_key").get<std::string>(), "suspended",
                            "Scheduled workflow could not be admitted: " + message);
                    }
                } catch (...) {
                    // Reconciliation on the next tick or project reopen handles an unrecorded decision.
                }
            }
        }
    }
}

void ProjectRuntimeManager::abort_worker_output_leases(const std::string &session_id,
                                                        const std::string &run_id) noexcept {
    try {
        std::lock_guard publication_lock(publication_mutex_);
        std::unique_lock lock(mutex_);
        const auto project = projects_.find(session_id);
        if (project == projects_.end()) return;
        ResultStore store(project->second->get_database_path());
        std::vector<ResultLease> abandoned;
        const auto prefix = session_id + ":";
        for (auto iterator = data_proxy_leases_.begin(); iterator != data_proxy_leases_.end();) {
            if (iterator->first.rfind(prefix, 0) == 0 && iterator->second.run_id == run_id) {
                abandoned.push_back(std::move(iterator->second));
                iterator = data_proxy_leases_.erase(iterator);
            } else {
                ++iterator;
            }
        }
        lock.unlock();
        for (const auto &lease : abandoned) {
            try { store.abort(lease); } catch (...) {}
        }
    } catch (...) {
        // Worker completion must not be masked by best-effort staging cleanup.
    }
}

std::filesystem::path ProjectRuntimeManager::canonical_database_path(const std::filesystem::path &path) {
    std::error_code error;
    auto result = std::filesystem::weakly_canonical(path, error);
    if (error) result = std::filesystem::absolute(path, error).lexically_normal();
    return result.lexically_normal();
}

void ProjectRuntimeManager::ensure_database_is_not_open(const std::filesystem::path &path) const {
    const auto canonical = canonical_database_path(path);
    for (const auto &[session_id, project] : projects_) {
        if (canonical_database_path(project->get_database_path()) == canonical)
            throw std::invalid_argument("database is already open in project session " + session_id);
    }
}

ProjectSessionDto ProjectRuntimeManager::describe(const std::string &session_id,
                                                   const Project &project) const {
    std::error_code error;
    const auto size = std::filesystem::file_size(project.get_database_path(), error);
    const ResultStore result_store(project.get_database_path());
    // Project opening must not hash every multi-gigabyte payload. Individual result
    // access performs full integrity validation; inspection still reports the
    // lightweight store size for the project card.
    const auto inspection = result_store.inspect(false, true);
    return ProjectSessionDto{session_id,
                             path_to_utf8(project.get_database_path().parent_path()),
                             error ? 0 : size,
                             project.get_plugins(),
                             inspection.to_json()};
}

ProjectSessionDto ProjectRuntimeManager::create(const std::string &session_id,
                                                 const ProjectOptions &options) {
    std::lock_guard lock(mutex_);
    if (projects_.contains(session_id)) throw std::invalid_argument("project session already exists");
    const auto layout = ProjectLayout::from_container(options.database_path.parent_path());
    if (options.database_path.filename() != ProjectLayout::kDatabaseFilename ||
        canonical_database_path(options.database_path) != canonical_database_path(layout.database()))
        throw std::invalid_argument("Project database must be project.duckdb inside its .sf folder");
    ensure_database_is_not_open(layout.database());
    std::error_code error;
    if (!std::filesystem::is_directory(layout.container().parent_path(), error) || error)
        throw std::invalid_argument("Project parent folder does not exist: " + layout.container().parent_path().string());
    if (!std::filesystem::create_directory(layout.container(), error) || error)
        throw std::invalid_argument("Project folder already exists or cannot be created: " + layout.container().string());
    std::shared_ptr<detail::ProjectFolderLock> folder_lock;
    try {
    folder_lock = detail::lock_project_folder(layout.container());
    ProjectOptions initialized_options = options;
    const auto store = ResultStore(layout.database()).initialize(false);
    initialized_options.result_store_id = store.store_id;
    auto project = std::make_shared<Project>(Project::create(initialized_options));
    project->set_result_cache_lookup([database_path = project->get_database_path()](const std::string &key) {
        return ResultStore(database_path).find_cached_results(key);
    });
    project->set_workflow_input_resolver([this, session_id](const Workflow &execution_workflow,
                                                            const std::string &operation_id,
                                                            const Json &current_results) {
        return resolve_workflow_inputs(session_id, execution_workflow, operation_id, current_results);
    });
    project->set_workflow_result_payload_resolver(
        [database_path = project->get_database_path()](const Json &reference) {
            const auto result_id = reference.value("result_id", std::string{});
            if (result_id.empty())
                throw Error(ErrorCode::WorkflowValidation,
                            "JSON workflow result reference has no result_id");
            return ResultStore(database_path).read_json_payload(result_id);
        });
    if (operation_log_callback_)
        project->set_operation_log_callback([this, session_id](std::string_view operation_id, std::string_view message) {
            operation_log_callback_(session_id, operation_id, message);
        });
    if (operation_event_callback_)
        project->set_operation_event_callback([this, session_id](std::string_view operation_id, std::string_view type, const Json &payload) {
            if (type == "operation.started" || type == "operation.completed" ||
                type == "operation.skipped") {
                std::lock_guard lock(mutex_);
                auto &progress = workflow_progress_[session_id];
                const auto steps = workflow_operation_steps_.find(session_id);
                if (steps != workflow_operation_steps_.end()) {
                    const auto step = steps->second.find(std::string(operation_id));
                    // Loop body events have iteration-specific IDs. They are
                    // reported separately and do not count as top-level steps.
                    if (step != steps->second.end()) {
                        if (type == "operation.started") progress["current_step"] = step->second;
                        else progress["completed"] = progress.value("completed", 0) + 1;
                    }
                }
            }
            operation_event_callback_(session_id, operation_id, type, payload);
        });
    const auto result = describe(session_id, *project);
    workflow_definitions_[session_id] = project->get_workflow();
    projects_.emplace(session_id, std::move(project));
    project_folder_locks_.emplace(session_id, std::move(folder_lock));
    workflow_states_[session_id] = kWorkflowIdle;
    return result;
    } catch (...) {
        folder_lock.reset();
        std::filesystem::remove_all(layout.container(), error);
        throw;
    }
}

ProjectSessionDto ProjectRuntimeManager::open(const std::string &session_id,
                                               const ProjectOptions &options) {
    std::lock_guard lock(mutex_);
    const auto layout = ProjectLayout::from_container(options.database_path.parent_path());
    if (options.database_path.filename() != ProjectLayout::kDatabaseFilename ||
        canonical_database_path(options.database_path) != canonical_database_path(layout.database()))
        throw std::invalid_argument("Project database must be project.duckdb inside its .sf folder");
    const auto canonical = canonical_database_path(layout.database());
    for (const auto &[existing_session, existing_project] : projects_)
        if (canonical_database_path(existing_project->get_database_path()) == canonical)
            return describe(existing_session, *existing_project);
    if (projects_.contains(session_id)) throw std::invalid_argument("project session already exists");
    ensure_database_is_not_open(layout.database());
    if (!std::filesystem::is_regular_file(layout.database()))
        throw std::runtime_error("Project database is missing at " + layout.database().string());
    if (!std::filesystem::is_directory(layout.data()))
        throw std::runtime_error("Project result store is missing at " + layout.data().string());
    lockfile_detail::enforce_project_plugin_lockfile(layout.container(), configuration_path_);
    auto folder_lock = detail::lock_project_folder(layout.container());
    ResultStore result_store(layout.database());
    const auto prior_store = result_store.inspect(false, false);
    if (prior_store.status != ResultStoreStatus::ready)
        throw std::runtime_error("Project result store is unavailable at " + prior_store.root.string() +
            (prior_store.error.empty() ? std::string{} : ": " + prior_store.error) +
            ". No files or registrations were changed. Restore the matching data folder or open the project "
            "with the matching streamfind release and rerun its workflow.");
    ProjectOptions verified_options = options;
    verified_options.result_store_id = prior_store.store_id;
    auto project = std::make_shared<Project>(Project::open(verified_options));
    project->set_result_cache_lookup([database_path = project->get_database_path()](const std::string &key) {
        return ResultStore(database_path).find_cached_results(key);
    });
    project->set_workflow_input_resolver([this, session_id](const Workflow &execution_workflow,
                                                            const std::string &operation_id,
                                                            const Json &current_results) {
        return resolve_workflow_inputs(session_id, execution_workflow, operation_id, current_results);
    });
    project->set_workflow_result_payload_resolver(
        [database_path = project->get_database_path()](const Json &reference) {
            const auto result_id = reference.value("result_id", std::string{});
            if (result_id.empty())
                throw Error(ErrorCode::WorkflowValidation,
                            "JSON workflow result reference has no result_id");
            return ResultStore(database_path).read_json_payload(result_id);
        });
    if (operation_log_callback_)
        project->set_operation_log_callback([this, session_id](std::string_view operation_id, std::string_view message) {
            operation_log_callback_(session_id, operation_id, message);
        });
    if (operation_event_callback_)
        project->set_operation_event_callback([this, session_id](std::string_view operation_id, std::string_view type, const Json &payload) {
            if (type == "operation.started" || type == "operation.completed" ||
                type == "operation.skipped") {
                std::lock_guard lock(mutex_);
                auto &progress = workflow_progress_[session_id];
                const auto steps = workflow_operation_steps_.find(session_id);
                if (steps != workflow_operation_steps_.end()) {
                    const auto step = steps->second.find(std::string(operation_id));
                    if (step != steps->second.end()) {
                        if (type == "operation.started") progress["current_step"] = step->second;
                        else progress["completed"] = progress.value("completed", 0) + 1;
                    }
                }
            }
            operation_event_callback_(session_id, operation_id, type, payload);
        });
    auto result = describe(session_id, *project);
    workflow_definitions_[session_id] = project->get_workflow();
    projects_.emplace(session_id, std::move(project));
    project_folder_locks_.emplace(session_id, std::move(folder_lock));
    workflow_states_[session_id] = kWorkflowIdle;
    return result;
}

ProjectSessionDto ProjectRuntimeManager::close(const std::string &session_id) {
    std::thread worker;
    std::thread operation_worker;
    ProjectSessionDto result;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        if (workflow_cancellations_.contains(session_id))
            throw std::invalid_argument("workflow is already running");
        if (operation_cancellations_.contains(session_id))
            throw std::invalid_argument("cannot close a project while an operation is running");
        if (const auto run = operation_runs_.find(session_id); run != operation_runs_.end() &&
            (run->second.value("state", "") == "queued" || run->second.value("state", "") == "running" ||
             run->second.value("state", "") == "cancelling"))
            throw std::invalid_argument("cannot close a project while an operation is running");
        result = describe(session_id, *iterator->second);
        if (const auto cancellation = workflow_cancellations_.find(session_id); cancellation != workflow_cancellations_.end()) {
            cancellation->second->store(true);
            workflow_states_[session_id] = "cancelling";
        }
        if (const auto active = active_workers_.find(session_id); active != active_workers_.end() && active->second)
            active->second->cancel();
        if (const auto worker_iterator = workflow_workers_.find(session_id); worker_iterator != workflow_workers_.end()) {
            worker = std::move(worker_iterator->second);
            workflow_workers_.erase(worker_iterator);
        }
        if (const auto operation_iterator = operation_workers_.find(session_id);
            operation_iterator != operation_workers_.end()) {
            operation_worker = std::move(operation_iterator->second);
            operation_workers_.erase(operation_iterator);
        }
    }
    if (worker.joinable()) worker.join();
    if (operation_worker.joinable()) operation_worker.join();
    {
        std::lock_guard lock(mutex_);
        projects_.erase(session_id);
        project_folder_locks_.erase(session_id);
        {
            std::lock_guard cache_lock(result_cache_mutex_);
        }
        clear_decoded_trace_cache_locked();
        workflow_definitions_.erase(session_id);
        workflow_states_.erase(session_id);
        workflow_cancellations_.erase(session_id);
        workflow_progress_.erase(session_id);
        workflow_execution_modes_.erase(session_id);
        workflow_operation_steps_.erase(session_id);
        operation_runs_.erase(session_id);
    }
    return result;
}

Json ProjectRuntimeManager::workflow_definition(const std::string &session_id) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    const auto workflow = workflow_definitions_.at(session_id);
    Json diagnostics = Json::array();
    try {
        workflow.validate(*operations_);
    } catch (const std::exception &error) {
        diagnostics.push_back(Json{{"message", error.what()}});
    }
    return Json{{"session_id", session_id}, {"state", diagnostics.empty() ? "validated" : "failed"},
                {"workflow", workflow.to_json()}, {"valid", diagnostics.empty()}, {"diagnostics", diagnostics}};
}

Json ProjectRuntimeManager::project_configuration(const std::string &session_id) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    return iterator->second->get_configuration();
}

Json ProjectRuntimeManager::set_project_configuration(
    const std::string &session_id, const Json &configuration, std::int64_t expected_revision) {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    const auto current_revision = iterator->second->get_configuration().value("configuration_revision", std::int64_t{0});
    if (expected_revision != current_revision)
        throw ProjectConfigurationRevisionConflict(expected_revision, current_revision);
    return iterator->second->set_configuration(configuration, expected_revision);
}

Json ProjectRuntimeManager::scheduler_state(const std::string &session_id,
                                           std::size_t history_limit,
                                           std::size_t history_offset) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    return iterator->second->get_scheduler_state(history_limit, history_offset);
}

Json ProjectRuntimeManager::audit_trail(const std::string &session_id) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    Json output = Json::array();
    for (const auto &entry : iterator->second->get_audit_trail())
        output.push_back({{"operation_type", entry.operation_type},
                          {"object_type", entry.object_type},
                          {"details", entry.details},
                          {"created_at", entry.created_at}});
    return output;
}

Json ProjectRuntimeManager::copy_project(const std::string &session_id,
                                         const std::filesystem::path &destination_project_path) {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    const auto layout = ProjectLayout::from_container(destination_project_path);
    ensure_database_is_not_open(layout.database());
    std::error_code error;
    if (!std::filesystem::create_directory(layout.container(), error) || error)
        throw std::invalid_argument("Project folder already exists or cannot be created: " + layout.container().string());
    std::shared_ptr<detail::ProjectFolderLock> folder_lock;
    try {
        folder_lock = detail::lock_project_folder(layout.container());
        ProjectOptions options;
        options.database_path = layout.database();
        const auto store = ResultStore(layout.database()).initialize(false);
        options.result_store_id = store.store_id;
        auto copy = iterator->second->copy(options);
        Json response;
        to_json(response, describe(session_id, copy));
        response["session_id"] = nullptr;
        return response;
    } catch (...) {
    folder_lock.reset();
        std::filesystem::remove_all(layout.container(), error);
        throw;
    }
}

Json ProjectRuntimeManager::validate_workflow(const std::string &session_id, const Json &definition) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    auto workflow = definition.is_null() ? workflow_definitions_.at(session_id) : Workflow::from_json(definition);
    Json diagnostics = Json::array();
    try {
        workflow.validate(*operations_);
    } catch (const std::exception &error) {
        diagnostics.push_back(Json{{"message", error.what()}});
    }
    return Json{{"session_id", session_id}, {"state", diagnostics.empty() ? "validated" : "failed"},
                {"workflow", workflow.to_json()}, {"valid", diagnostics.empty()}, {"diagnostics", diagnostics}};
}

Json ProjectRuntimeManager::save_workflow(const std::string &session_id, const Json &definition,
                                          bool require_connected_inputs) {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    if (!definition.is_object() || !definition.contains("metadata") ||
        !definition.at("metadata").is_object() ||
        !definition.at("metadata").contains("definition_revision") ||
        !definition.at("metadata").at("definition_revision").is_number_integer())
        throw std::invalid_argument("workflow save requires the definition_revision returned by the latest workflow read");
    auto workflow = Workflow::from_json(definition);
    const auto current = workflow_definitions_.at(session_id);
    const auto expected_revision = workflow.definition_revision;
    if (expected_revision != current.definition_revision)
        throw WorkflowRevisionConflict(expected_revision, current.definition_revision);
    if (workflow.workflow_id.empty()) workflow.workflow_id = current.workflow_id.empty() ? "workflow" : current.workflow_id;
    const bool execution_definition_unchanged =
        detail::workflow_without_layout_and_metadata(workflow.to_json()) ==
        detail::workflow_without_layout_and_metadata(current.to_json());
    workflow.version = execution_definition_unchanged
        ? current.version : std::max(current.version + 1, workflow.version);
    workflow.definition_revision = current.definition_revision + 1;
    iterator->second->set_workflow(workflow, *operations_, require_connected_inputs);
    workflow_definitions_[session_id] = workflow;
    return Json{{"workflow", workflow.to_json()}, {"valid", true}, {"diagnostics", Json::array()}};
}

Json ProjectRuntimeManager::clear_workflow_history(const std::string &session_id) {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    iterator->second->clear_workflow_history();
    return Json{{"workflow", iterator->second->get_workflow().to_json()}, {"cleared", true}};
}

Json ProjectRuntimeManager::clear_result_cache(const std::string &session_id) {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    iterator->second->clear_result_cache();
    const auto invalidated_results = ResultStore(iterator->second->get_database_path()).clear_cache();
    {
        std::lock_guard cache_lock(result_cache_mutex_);
    }
    clear_decoded_trace_cache_locked();
    return Json{{"workflow", iterator->second->get_workflow().to_json()},
                {"cleared", true},
                {"invalidated_results", invalidated_results}};
}

Json ProjectRuntimeManager::clear_all_results(const std::string &session_id) {
    std::filesystem::path database_path;
    Json workflow_json;
    std::vector<std::string> result_ids;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        database_path = iterator->second->get_database_path();
        const auto inventory = iterator->second->get_result_inventory();
        for (const auto &entry : inventory) {
            const auto value = entry.find("result_id");
            if (value != entry.end() && value->is_string() && !value->get<std::string>().empty())
                result_ids.push_back(value->get<std::string>());
        }
        for (const auto &manifest : ResultStore(database_path).published_results()) {
            const auto value = manifest.find("result_id");
            if (value != manifest.end() && value->is_string() && !value->get<std::string>().empty())
                result_ids.push_back(value->get<std::string>());
        }
        iterator->second->clear_all_results();
        workflow_json = iterator->second->get_workflow().to_json();
        workflow_states_[session_id] = kWorkflowIdle;
        workflow_progress_[session_id] = Json{{"completed", 0},
                                             {"total", workflow_definitions_.at(session_id).operations.size()},
                                             {"current_step", 0}};
        clear_decoded_trace_cache_locked();
    }

    // Published result deletion can recurse through large Arrow payloads. Do
    // not hold the project-manager mutex while performing filesystem cleanup:
    // health, workflow snapshots, and unrelated project requests must remain
    // responsive while a result is being removed.
    const ResultStore store(database_path);
    store.remove_published_results(result_ids);
    {
        std::lock_guard cache_lock(result_cache_mutex_);
    }
    return Json{{"workflow", workflow_json}, {"cleared", true}};
}

Json ProjectRuntimeManager::clear_node_results(const std::string &session_id, const std::string &producer_instance) {
    std::filesystem::path database_path;
    Json workflow_json;
    std::vector<std::string> result_ids;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        database_path = iterator->second->get_database_path();
        const auto inventory = iterator->second->get_result_inventory();
        for (const auto &entry : inventory) {
            const auto producer = entry.find("producer_instance");
            const auto result = entry.find("result_id");
            if (producer != entry.end() && producer->is_string() && producer->get<std::string>() == producer_instance &&
                result != entry.end() && result->is_string() && !result->get<std::string>().empty())
                result_ids.push_back(result->get<std::string>());
        }
        for (const auto &manifest : ResultStore(database_path).published_results()) {
            const auto producer = manifest.find("producer_instance");
            const auto result = manifest.find("result_id");
            if (producer != manifest.end() && producer->is_string() && producer->get<std::string>() == producer_instance &&
                result != manifest.end() && result->is_string() && !result->get<std::string>().empty())
                result_ids.push_back(result->get<std::string>());
        }
        ResultStore(database_path).validate_result_deletion(result_ids);
        iterator->second->clear_results_for_producer_instance(producer_instance);
        workflow_json = iterator->second->get_workflow().to_json();
        clear_decoded_trace_cache_locked();
    }

    // Keep recursive result-directory removal outside mutex_ so a large Arrow
    // artifact cannot block service health and workflow-state requests.
    const ResultStore store(database_path);
    store.remove_published_results(result_ids);
    {
        std::lock_guard cache_lock(result_cache_mutex_);
    }
    return Json{{"workflow", workflow_json}, {"cleared", true}, {"producer_instance", producer_instance}};
}

Json ProjectRuntimeManager::workflow_snapshot(const std::string &session_id) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    const auto workflow = workflow_definitions_.at(session_id);
    const auto state = workflow_states_.find(session_id);
    const std::string effective_state = state == workflow_states_.end() ? kWorkflowIdle : state->second;
    const auto progress = workflow_progress_.find(session_id);
    auto progress_snapshot = progress == workflow_progress_.end()
        ? Json{{"completed", 0}, {"total", workflow.operations.size()}, {"current_step", 0}}
        : progress->second;
    const auto active_worker = active_workers_.find(session_id);
    if (active_worker != active_workers_.end() && active_worker->second) {
        const auto metadata = active_worker->second->metadata();
        const bool workflow_active = effective_state == "queued" || effective_state == "running" ||
                                     effective_state == "cancelling" || workflow_cancellations_.contains(session_id);
        const bool operation_active = operation_cancellations_.contains(session_id);
        if (!workflow_active && !operation_active) {
            return Json{{"session_id", session_id}, {"state", "idle"},
                        {"progress", progress_snapshot},
                        {"execution", Json::array()}, {"worker", metadata.to_json()}};
        }
        const auto worker_state = metadata.state == "cancelling" ? "cancelling" : "running";
        return Json{{"session_id", session_id}, {"state", worker_state},
                    {"progress", progress_snapshot},
                    {"execution", Json::array()}, {"worker", metadata.to_json()}};
    }
    if (effective_state == "queued" || effective_state == "running" || effective_state == "cancelling") {
        Json snapshot{{"session_id", session_id}, {"state", effective_state},
                    {"progress", progress_snapshot},
                    {"execution", Json::array()}};
        snapshot["worker"] = nullptr;
        return snapshot;
    }
    const auto summary = iterator->second->get_workflow_execution_summary();
    std::string persisted_state = effective_state;
    const auto completed = [&summary] {
        try { return static_cast<std::size_t>(std::stoull(summary.value("completed_steps", std::string{"0"}))); }
        catch (...) { return std::size_t{0}; }
    }();
    const auto current_step = [&summary] {
        try { return static_cast<std::uint64_t>(std::stoull(summary.value("current_step", std::string{"0"}))); }
        catch (...) { return std::uint64_t{0}; }
    }();
    const auto total = progress_snapshot.value("total", workflow.operations.size());
    progress_snapshot["total"] = total;
    progress_snapshot["completed"] = std::min(completed, total);
    progress_snapshot["current_step"] = total == 0 ? 0 : std::min(current_step, static_cast<std::uint64_t>(total - 1));
    const auto execution_status = summary.value("execution_status", std::string{"idle"});
    if (execution_status == "completed") progress_snapshot["completed"] = total;
    if (progress_snapshot.value("launch_id", std::string{}).empty() &&
        !summary.value("launch_id", std::string{}).empty())
        progress_snapshot["launch_id"] = summary.at("launch_id");
    if (execution_status == "idle") persisted_state = kWorkflowIdle;
    else if (execution_status == "failed") persisted_state = "failed";
    else if (execution_status == "interrupted") persisted_state = "interrupted";
    else if (execution_status == "running") persisted_state = "running";
    else if (execution_status == "completed") persisted_state = "completed";
    else if (execution_status == "cancelled") persisted_state = "cancelled";
    Json snapshot{{"session_id", session_id}, {"state", persisted_state},
                {"progress", progress_snapshot},
                {"execution_available", true},
                {"variable_outputs", iterator->second->get_workflow_variable_outputs()}};
    snapshot["worker"] = nullptr;
    return snapshot;
}

Json ProjectRuntimeManager::health_snapshot() const {
    std::lock_guard lock(mutex_);
    std::size_t active_workflows = 0;
    for (const auto &[session_id, state] : workflow_states_) {
        (void)session_id;
        if (state == "queued" || state == "running" || state == "cancelling") ++active_workflows;
    }
    const auto active_workers = active_workers_.size();
    return Json{{"alive", true}, {"ready", true},
                {"state", active_workers > 0 || active_workflows > 0 ? "busy" : "ready"},
                {"active_workers", active_workers}, {"active_workflows", active_workflows},
                {"attached_projects", projects_.size()}};
}

Json ProjectRuntimeManager::operation_snapshot(const std::string &session_id,
                                               const std::string &operation_instance) const {
    std::lock_guard lock(mutex_);
    if (!projects_.contains(session_id)) throw std::invalid_argument("project session not found");
    const auto run = operation_runs_.find(session_id);
    if (run != operation_runs_.end() &&
        run->second.value("operation_instance", std::string{}) == operation_instance) {
        auto snapshot = run->second;
        const auto worker = active_workers_.find(session_id);
        snapshot["worker"] = worker != active_workers_.end() && worker->second
            ? worker->second->metadata().to_json() : Json(nullptr);
        return snapshot;
    }
    const auto worker = active_workers_.find(session_id);
    if (worker == active_workers_.end())
        return Json{{"session_id", session_id}, {"operation_instance", operation_instance},
                    {"state", "idle"}, {"worker", nullptr}};
    auto metadata = worker->second->metadata();
    return Json{{"session_id", session_id}, {"operation_instance", operation_instance},
                {"state", metadata.state}, {"worker", metadata.to_json()}};
}

Json ProjectRuntimeManager::start_operation(const std::string &session_id,
                                             const std::string &operation_id,
                                             const Json &parameters,
                                             const std::string &operation_instance,
                                             const Json &inputs, const Json &scope) {
    const auto effective_instance = operation_instance.empty() ? operation_id : operation_instance;
    const auto run_id = detail::create_operation_run_id();
    std::thread previous;
    auto cancellation = std::make_shared<std::atomic_bool>(false);
    Json accepted{{"run_id", run_id}, {"session_id", session_id},
                  {"operation_id", operation_id}, {"operation_instance", effective_instance},
                  {"state", "queued"}, {"started_at_ms", detail::unix_time_milliseconds()},
                  {"updated_at_ms", detail::unix_time_milliseconds()}, {"worker", nullptr}};
    {
        std::lock_guard lock(mutex_);
        if (!projects_.contains(session_id)) throw std::invalid_argument("project session not found");
        if (!operations_->find(operation_id)) throw std::invalid_argument("operation not found: " + operation_id);
        if (workflow_cancellations_.contains(session_id) || operation_cancellations_.contains(session_id))
            throw std::invalid_argument("another workflow or operation is already running for this project");
        if (const auto run = operation_runs_.find(session_id); run != operation_runs_.end() &&
            (run->second.value("state", "") == "queued" || run->second.value("state", "") == "running" ||
             run->second.value("state", "") == "cancelling"))
            throw std::invalid_argument("an operation is already running for this project");
        if (const auto worker = operation_workers_.find(session_id); worker != operation_workers_.end()) {
            previous = std::move(worker->second);
            operation_workers_.erase(worker);
        }
        operation_runs_[session_id] = accepted;
        operation_cancellations_[session_id] = cancellation;
    }
    if (previous.joinable()) previous.join();
    try {
        if (operation_event_callback_)
            operation_event_callback_(session_id, operation_id, "operation.started", accepted);
        std::lock_guard lock(mutex_);
        if (!projects_.contains(session_id)) throw std::invalid_argument("project session not found");
        const auto current = operation_runs_.find(session_id);
        if (current == operation_runs_.end() || current->second.value("run_id", "") != run_id)
            throw std::invalid_argument("operation run was replaced before it started");
        operation_workers_[session_id] = std::thread(
            [this, session_id, operation_id, effective_instance, parameters, inputs, scope, run_id, cancellation] {
                {
                    std::lock_guard lock(mutex_);
                    const auto found = operation_runs_.find(session_id);
                    if (found == operation_runs_.end() || found->second.value("run_id", "") != run_id) return;
                    found->second["state"] = "running";
                    found->second["updated_at_ms"] = detail::unix_time_milliseconds();
                }
                try {
                    const auto result = run_operation(session_id, operation_id, parameters,
                                                      effective_instance, inputs, cancellation, scope);
                    const bool cache_hit = result.is_object() && result.value("cache_hit", false);
                    {
                        std::lock_guard lock(mutex_);
                        const auto found = operation_runs_.find(session_id);
                        if (found == operation_runs_.end() || found->second.value("run_id", "") != run_id) return;
                        found->second["state"] = cancellation->load() ? "cancelled" : "completed";
                        found->second["updated_at_ms"] = detail::unix_time_milliseconds();
                        found->second["cache_hit"] = cache_hit;
                    }
                    {
                        std::lock_guard lock(mutex_);
                        operation_cancellations_.erase(session_id);
                        active_workers_.erase(session_id);
                    }
                    if (operation_event_callback_) {
                        Json payload{{"run_id", run_id}, {"operation_instance", effective_instance},
                                     {"cache_hit", cache_hit}};
                        if (result.is_object() && result.contains("variable_binding")) {
                            const auto &binding = result.at("variable_binding");
                            payload["variable_output"] = true;
                            payload["scope_path"] = binding.at("scope_path");
                            payload["output_result_ids"] = binding.at("output_result_ids");
                        }
                        operation_event_callback_(session_id, operation_id,
                            cancellation->load() ? "operation.cancelled" : "operation.completed", payload);
                    }
                } catch (const std::exception &error) {
                    {
                        std::lock_guard lock(mutex_);
                        const auto found = operation_runs_.find(session_id);
                        if (found == operation_runs_.end() || found->second.value("run_id", "") != run_id) return;
                        found->second["state"] = cancellation->load() ? "cancelled" : "failed";
                        found->second["updated_at_ms"] = detail::unix_time_milliseconds();
                        if (!cancellation->load()) found->second["error"] = error.what();
                        operation_cancellations_.erase(session_id);
                        active_workers_.erase(session_id);
                    }
                    if (operation_event_callback_)
                        operation_event_callback_(session_id, operation_id,
                            cancellation->load() ? "operation.cancelled" : "operation.failed",
                            Json{{"run_id", run_id}, {"operation_instance", effective_instance},
                                 {"message", error.what()}});
                } catch (...) {
                    {
                        std::lock_guard lock(mutex_);
                        const auto found = operation_runs_.find(session_id);
                        if (found == operation_runs_.end() || found->second.value("run_id", "") != run_id) return;
                        found->second["state"] = "failed";
                        found->second["updated_at_ms"] = detail::unix_time_milliseconds();
                        found->second["error"] = "operation failed with an unknown error";
                        operation_cancellations_.erase(session_id);
                        active_workers_.erase(session_id);
                    }
                    if (operation_event_callback_)
                        operation_event_callback_(session_id, operation_id, "operation.failed",
                            Json{{"run_id", run_id}, {"operation_instance", effective_instance},
                                 {"message", "operation failed with an unknown error"}});
                }
            });
    } catch (const std::exception &error) {
        std::lock_guard lock(mutex_);
        const auto current = operation_runs_.find(session_id);
        if (current != operation_runs_.end() && current->second.value("run_id", "") == run_id) {
            current->second["state"] = "failed";
            current->second["error"] = error.what();
            current->second["updated_at_ms"] = detail::unix_time_milliseconds();
        }
        operation_cancellations_.erase(session_id);
        throw;
    }
    return accepted;
}

Json ProjectRuntimeManager::result_inventory(const std::string &session_id) const {
    std::filesystem::path database_path;
    Json inventory;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        database_path = iterator->second->get_database_path();
        inventory = iterator->second->get_result_inventory();
    }
    std::unordered_map<std::string, Json> registered_results;
    for (auto metadata : inventory) {
        const auto id = metadata.value("result_id", std::string{});
        if (id.empty()) continue;
        const auto revision = metadata.find("workflow_revision");
        if (revision != metadata.end() && revision->is_string()) {
            const auto text = revision->get<std::string>();
            int parsed_revision = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed_revision);
            if (error != std::errc{} || end != text.data() + text.size() || parsed_revision < 0)
                throw std::runtime_error("result registry contains an invalid workflow_revision for " + id);
            metadata["workflow_revision"] = parsed_revision;
        } else if (revision != metadata.end() &&
                   (!revision->is_number_integer() || revision->get<std::int64_t>() < 0)) {
            throw std::runtime_error("result registry contains an invalid workflow_revision for " + id);
        }
        registered_results[id] = std::move(metadata);
    }
    const ResultStore store(database_path);
    Json results = Json::array();
    for (const auto &manifest : store.published_results()) {
        const auto result_id = manifest.value("result_id", std::string{});
        const auto registration = registered_results.find(result_id);
        // The manifest owns payload availability; DuckDB owns project-local
        // registration and workflow provenance. Expose only committed results
        // that have both records.
        if (result_id.empty() || registration == registered_results.end() ||
            registration->second.value("status", std::string{}) != "published")
            continue;
        auto result = manifest;
        for (const auto &[name, value] : registration->second.items()) {
            // File-backed JSON/table payloads live in the result store. A NULL
            // metadata payload must not replace the manifest's relative file
            // locator before the renderer resolves the JSON file or table ID.
            if (name == "payload" && value.is_null()) continue;
            result[name] = value;
        }
        result["result_id"] = result_id;
        result["status"] = "published";
        result["representation"] = manifest.value("kind", std::string{"binary"});
        if (result.value("representation", std::string{}) == "table" &&
            result.contains("schema") && result.at("schema").is_array())
            result["columns"] = result["schema"];
        if (manifest.contains("contract_id")) result["contract_id"] = manifest.at("contract_id");
        results.push_back(std::move(result));
    }
    return results;
}

Json ProjectRuntimeManager::current_result_inventory(const std::string &session_id) const {
    const bool timing_enabled = detail::result_timing_log_enabled();
    const auto request_started = timing_enabled ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    std::filesystem::path database_path;
    std::shared_ptr<Project> project;
    std::shared_ptr<void> project_folder_lock;
    Json inventory;
    double manager_lock_wait_ms = 0.0;
    double registry_query_ms = 0.0;
    {
        const auto lock_started = timing_enabled ? std::chrono::steady_clock::now() :
            std::chrono::steady_clock::time_point{};
        std::unique_lock lock(mutex_);
        if (timing_enabled)
            manager_lock_wait_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - lock_started).count();
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        project = iterator->second;
        database_path = project->get_database_path();
        const auto folder_lock = project_folder_locks_.find(session_id);
        if (folder_lock != project_folder_locks_.end()) project_folder_lock = folder_lock->second;
    }
    const auto query_started = timing_enabled ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    // The registry stores the semantic contract, which can be shared by several
    // ports of one operation. Resolve port identity from the published manifest
    // before selecting the latest result for each port.
    inventory = project->get_result_inventory();
    if (timing_enabled)
        registry_query_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - query_started).count();
    static_cast<void>(project_folder_lock);

    const ResultStore store(database_path);
    Json results = Json::array();
    std::map<std::pair<std::string, std::string>, std::size_t> result_indices;
    Json item_timings = Json::array();
    double manifest_describe_ms = 0.0;
    for (auto metadata : inventory) {
        const auto result_id = metadata.value("result_id", std::string{});
        if (result_id.empty() || metadata.value("status", std::string{}) != "published") continue;
        const auto revision = metadata.find("workflow_revision");
        if (revision != metadata.end() && revision->is_string()) {
            const auto text = revision->get<std::string>();
            int parsed_revision = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed_revision);
            if (error != std::errc{} || end != text.data() + text.size() || parsed_revision < 0)
                throw std::runtime_error("result registry contains an invalid workflow_revision for " + result_id);
            metadata["workflow_revision"] = parsed_revision;
        } else if (revision != metadata.end() &&
                   (!revision->is_number_integer() || revision->get<std::int64_t>() < 0)) {
            throw std::runtime_error("result registry contains an invalid workflow_revision for " + result_id);
        }

        Json manifest;
        const auto describe_started = timing_enabled ? std::chrono::steady_clock::now() :
            std::chrono::steady_clock::time_point{};
        try {
            manifest = store.describe_result_metadata(result_id);
        } catch (...) {
            if (timing_enabled) {
                const auto elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - describe_started).count();
                manifest_describe_ms += elapsed;
                item_timings.push_back(Json{{"result_id", result_id}, {"manifest_ms", elapsed},
                                            {"status", "unavailable"}});
            }
            // The project registry owns provenance; the manifest owns payload
            // availability. Do not expose an entry if either record is absent
            // or invalid.
            continue;
        }
        double describe_elapsed = 0.0;
        if (timing_enabled) {
            describe_elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - describe_started).count();
            manifest_describe_ms += describe_elapsed;
        }
        auto result = manifest;
        for (const auto &[name, value] : metadata.items()) {
            if (name == "payload" && value.is_null()) continue;
            result[name] = value;
        }
        result["result_id"] = result_id;
        result["status"] = "published";
        result["representation"] = manifest.value("kind", std::string{"binary"});
        if (result.value("representation", std::string{}) == "table" &&
            result.contains("schema") && result.at("schema").is_array())
            result["columns"] = result["schema"];
        if (manifest.contains("contract_id")) result["contract_id"] = manifest.at("contract_id");
        const auto port = result.value("output_port", result.value("output_port_id",
            result.value("contract_id", std::string{})));
        const auto key = std::make_pair(result.value("producer_instance", std::string{}), port);
        const auto existing = result_indices.find(key);
        if (existing == result_indices.end()) {
            result_indices.emplace(key, results.size());
            results.push_back(std::move(result));
        } else {
            auto &previous = results.at(existing->second);
            const auto rank = [](const Json &entry) {
                return std::make_tuple(entry.value("workflow_revision", 0),
                    entry.value("created_at", std::string{}), entry.value("result_id", std::string{}));
            };
            if (rank(result) > rank(previous)) previous = std::move(result);
        }
        if (timing_enabled)
            item_timings.push_back(Json{{"result_id", result_id}, {"manifest_ms", describe_elapsed},
                                        {"status", "published"}});
    }
    if (timing_enabled) {
        const auto total_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - request_started).count();
        detail::append_result_timing_log(Json{
            {"event", "result_inventory_stages"}, {"session_id", session_id},
            {"project_path", database_path.string()}, {"registry_rows", inventory.size()},
            {"returned_results", results.size()}, {"manager_lock_wait_ms", manager_lock_wait_ms},
            {"registry_query_ms", registry_query_ms}, {"manifest_describe_ms", manifest_describe_ms},
            {"assembly_and_logging_ms", total_ms - manager_lock_wait_ms - registry_query_ms - manifest_describe_ms},
            {"total_manager_ms", total_ms}, {"items", std::move(item_timings)}});
    }
    return results;
}

Json ProjectRuntimeManager::result_query(const std::string &session_id, const Json &request) const {
    std::filesystem::path database_path;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        database_path = iterator->second->get_database_path();
    }
    const auto result_id = request.value("result_id", std::string{});
    if (result_id.empty()) throw std::invalid_argument("result_id is required");
    const ResultStore store(database_path);
    try {
        const auto descriptor = store.describe_result(result_id);
        if (descriptor.value("kind", std::string{}) != "table")
            throw std::invalid_argument("result is not a table");
        if (descriptor.value("kind", std::string{}) == "table" &&
            (descriptor.value("format", std::string{}) == "arrow-ipc-file" ||
             descriptor.value("format", std::string{}) == "table-segments")) {
            const auto mode = request.value("mode", std::string{"page"});
            if (mode != "page" && mode != "sample" && mode != "detail" && mode != "eic" &&
                mode != "visualization" && mode != "distinct")
                throw std::invalid_argument("result table query mode must be page, sample, detail, eic, visualization, or distinct");
            const auto offset = request.value("offset", std::uintmax_t{0});
            const auto limit = std::clamp(request.value("limit", std::uintmax_t{1000}),
                                          std::uintmax_t{1}, std::uintmax_t{250000});
            if (mode == "distinct") {
                const auto requested = request.value("distinct_columns", Json::array());
                if (!requested.is_array() || requested.empty())
                    throw std::invalid_argument("distinct result query requires a non-empty distinct_columns array");
                std::vector<std::string> distinct_columns;
                for (const auto &column : requested) {
                    if (!column.is_string() || column.get<std::string>().empty())
                        throw std::invalid_argument("distinct_columns must contain non-empty names");
                    const auto name = column.get<std::string>();
                    const auto schema = descriptor.value("schema", Json::array());
                    const auto schema_column = std::find_if(schema.begin(), schema.end(),
                        [&](const Json &candidate) { return candidate.value("name", std::string{}) == name; });
                    if (schema_column == schema.end())
                        throw std::invalid_argument("distinct result query column not found: " + name);
                    if (std::find(distinct_columns.begin(), distinct_columns.end(), name) == distinct_columns.end())
                        distinct_columns.push_back(name);
                }

                const auto distinct = store.distinct_arrow_values(result_id, distinct_columns);
                return Json{{"result_id", result_id}, {"columns", Json::array()}, {"rows", Json::array()},
                            {"offset", 0}, {"limit", 0},
                            {"total_rows", descriptor.value("row_count", std::uintmax_t{0})},
                            {"returned_rows", 0}, {"mode", "distinct"}, {"has_more", false},
                            {"distinct", distinct}};
            }
            const auto format = descriptor.value("format", std::string{});
            const bool compact_rows = request.value("compact_rows", false);
            Json columns = descriptor.value("schema", Json::array());
            std::vector<std::string> projected_columns;
            if (!request.contains("columns") && columns.is_array()) {
                for (const auto &column : columns)
                    if (column.is_object() && column.value("name", Json{}).is_string())
                        projected_columns.push_back(column.at("name").get<std::string>());
            }
            if (request.contains("columns")) {
                if (!request.at("columns").is_array())
                    throw std::invalid_argument("result query columns must be an array");
                columns = Json::array();
                for (const auto &column : request.at("columns")) {
                    if (!column.is_string() || column.get<std::string>().empty())
                        throw std::invalid_argument("result query columns must contain non-empty names");
                    const auto name = column.get<std::string>();
                    if (name == "row_key") {
                        if (std::find(projected_columns.begin(), projected_columns.end(), name) == projected_columns.end()) {
                            projected_columns.push_back(name);
                            columns.push_back({{"name", name}, {"type", "string"}});
                        }
                        continue;
                    }
                    const auto schema_column = std::find_if(descriptor.at("schema").begin(), descriptor.at("schema").end(),
                        [&](const Json &candidate) { return candidate.value("name", std::string{}) == name; });
                    if (schema_column == descriptor.at("schema").end())
                        throw std::invalid_argument("result query column not found: " + name);
                    if (std::find(projected_columns.begin(), projected_columns.end(), name) != projected_columns.end())
                        continue;
                    projected_columns.push_back(name);
                    columns.push_back(*schema_column);
                }
                if (projected_columns.empty())
                    throw std::invalid_argument("result query columns must not be empty");
            }
            const auto read_batch = [&](std::uintmax_t batch_offset, std::uintmax_t batch_limit) {
                auto batch = store.read_arrow_ipc_batch(result_id, batch_offset, batch_limit, projected_columns);
                // Arrow payloads contain only operation columns.  Give every
                // immutable row the same stable offset key used by the query
                // and trace APIs without storing a redundant key column.
                if (!compact_rows) {
                    auto &batch_rows = batch["rows"];
                    if (batch_rows.is_array()) {
                        for (std::size_t index = 0; index < batch_rows.size(); ++index)
                            if (batch_rows.at(index).is_object() && !batch_rows.at(index).contains("row_key"))
                                batch_rows[index]["row_key"] = std::to_string(batch_offset + index);
                    }
                }
                return batch;
            };
            const auto compact_result_rows = [&](Json &rows) {
                if (!compact_rows || !rows.is_array()) return;
                for (auto &row : rows) {
                    if (!row.is_object()) continue;
                    Json compact = Json::array();
                    compact.get_ref<Json::array_t &>().reserve(projected_columns.size());
                    for (const auto &name : projected_columns)
                        compact.push_back(row.contains(name) ? row.at(name) : Json(nullptr));
                    row = std::move(compact);
                }
            };
            // An unfiltered table page is a row-range read, not a filtered
            // query. Use the immutable manifest row count and let the Arrow
            // reader seek directly to the requested record batches instead
            // of scanning the whole result merely to calculate total_rows.
            // This is the common path for the table renderer and keeps its
            // latency proportional to the requested page.
            if (request.contains("filters") && !request.at("filters").is_array())
                throw std::invalid_argument("result query filters must be an array");
            const auto filters = request.value("filters", Json::array());
            const bool has_filters = filters.is_array() && !filters.empty();
            const auto search_text = request.value("search", std::string{});
            const auto sort_column = request.value("sort_column", std::string{});
            const auto descending = request.value("descending", false);
            if (request.contains("row_keys") && (has_filters || !search_text.empty() || !sort_column.empty()))
                throw std::invalid_argument("row_keys cannot be combined with filters, search, or sorting");
            if (!has_filters && search_text.empty() && sort_column.empty() && !request.contains("row_keys")) {
                const auto row_count = descriptor.value("row_count", std::uintmax_t{0});
                Json page_rows = Json::array();
                std::uintmax_t page_offset = offset;
                while (page_rows.size() < limit && page_offset < row_count) {
                    const auto remaining = limit - page_rows.size();
                    const auto batch = read_batch(page_offset, std::min<std::uintmax_t>(remaining, 65536));
                    const auto batch_rows = batch.value("rows", Json::array());
                    if (!batch_rows.is_array() || batch_rows.empty()) break;
                    for (const auto &row : batch_rows) page_rows.push_back(row);
                    page_offset += batch_rows.size();
                }
                compact_result_rows(page_rows);
                return Json{{"result_id", result_id}, {"columns", columns}, {"rows", page_rows},
                            {"offset", offset}, {"limit", limit}, {"total_rows", row_count},
                            {"returned_rows", page_rows.size()}, {"mode", mode},
                            {"has_more", offset + page_rows.size() < row_count}};
            }
            // Filter scans should not decode every requested output column.
            // This matters for mass-spectrometry tables where trace columns
            // are large Arrow lists but filters usually target a few scalars.
            // Scan only predicate columns, retain row offsets for the requested
            // page, then fetch/project the matching output rows by Arrow batch.
            if ((has_filters || !search_text.empty() || !sort_column.empty()) && !request.contains("row_keys")) {
                std::uintmax_t matched_rows = 0;
                std::vector<std::uintmax_t> selected_offsets;
                selected_offsets.reserve(static_cast<std::size_t>(std::min<std::uintmax_t>(limit, 65536)));
                Json query_stats = Json::object();
                const auto native_scan = store.scan_arrow_scalar_filters(
                    result_id, filters, offset, limit, search_text, sort_column, descending);
                if (!native_scan.is_object())
                    throw std::invalid_argument("result query uses an unsupported Arrow filter column or operator");
                matched_rows = native_scan.value("total_rows", std::uintmax_t{0});
                query_stats = {{"arrow_batches_scanned", native_scan.value("batches_scanned", std::uintmax_t{0})},
                               {"arrow_batches_skipped", native_scan.value("batches_skipped", std::uintmax_t{0})}};
                for (const auto &row_offset : native_scan.value("offsets", Json::array()))
                    if (row_offset.is_number_unsigned() || row_offset.is_number_integer())
                        selected_offsets.push_back(row_offset.get<std::uintmax_t>());

                if (native_scan.value("indexed", false)) {
                    auto selected_rows = store.read_arrow_ipc_rows(result_id, selected_offsets, projected_columns);
                    for (std::size_t index = 0; index < selected_rows.size(); ++index) {
                        auto &row = selected_rows[index];
                        if (!compact_rows && row.is_object() && !row.contains("row_key"))
                            row["row_key"] = std::to_string(selected_offsets[index]);
                    }
                    compact_result_rows(selected_rows);
                    return Json{{"result_id", result_id}, {"columns", columns}, {"rows", selected_rows},
                                {"offset", offset}, {"limit", limit}, {"total_rows", matched_rows},
                                {"returned_rows", selected_rows.size()}, {"mode", mode},
                                {"has_more", offset + selected_rows.size() < matched_rows},
                                {"query_stats", query_stats}};
                }

                // Fetch matching rows in the largest supported Arrow block.
                // Reading many small pages repeatedly reopened the IPC reader
                // and walked its record-batch directory for every page, which
                // made large filtered chromatogram results appear stuck.
                const auto page_size = std::uintmax_t{65536};
                std::unordered_set<std::uintmax_t> pages;
                for (const auto source_offset : selected_offsets)
                    pages.insert((source_offset / page_size) * page_size);
                std::unordered_map<std::uintmax_t, Json> loaded_rows;
                for (const auto page : pages) {
                    const auto batch = read_batch(page, page_size);
                    const auto source_rows = batch.value("rows", Json::array());
                    if (!source_rows.is_array()) continue;
                    for (std::size_t index = 0; index < source_rows.size(); ++index)
                        loaded_rows.emplace(page + index, source_rows.at(index));
                }
                Json filtered_rows = Json::array();
                for (const auto source_offset : selected_offsets) {
                    const auto row = loaded_rows.find(source_offset);
                    if (row == loaded_rows.end()) continue;
                    auto projected = row->second;
                    if (columns.is_array() && !columns.empty()) {
                        projected = Json::object();
                        for (const auto &column : columns) {
                            const auto name = column.value("name", std::string{});
                            if (!name.empty() && row->second.contains(name)) projected[name] = row->second.at(name);
                        }
                    }
                    filtered_rows.push_back(std::move(projected));
                }
                compact_result_rows(filtered_rows);
                return Json{{"result_id", result_id}, {"columns", columns}, {"rows", filtered_rows},
                            {"offset", offset}, {"limit", limit}, {"total_rows", matched_rows},
                            {"returned_rows", filtered_rows.size()}, {"mode", mode},
                            {"has_more", offset + filtered_rows.size() < matched_rows},
                            {"query_stats", query_stats}};
            }
            const auto requested_row_keys = request.value("row_keys", Json::array());
            if (request.contains("row_keys") && requested_row_keys.is_array()) {
                std::vector<std::uintmax_t> requested_offsets;
                requested_offsets.reserve(requested_row_keys.size());
                for (const auto &requested : requested_row_keys) {
                    if (!requested.is_string()) continue;
                    const auto &key = requested.get_ref<const std::string &>();
                    std::uintmax_t row_offset = 0;
                    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), row_offset);
                    if (parsed.ec == std::errc{} && parsed.ptr == key.data() + key.size() &&
                        row_offset < descriptor.value("row_count", std::uintmax_t{0}))
                        requested_offsets.push_back(row_offset);
                }
                Json cached_rows = Json::array();
                const auto page_size = std::uintmax_t{4096};
                std::unordered_set<std::uintmax_t> pages;
                for (const auto source_offset : requested_offsets)
                    pages.insert((source_offset / page_size) * page_size);
                std::unordered_map<std::uintmax_t, Json> loaded_rows;
                for (const auto page : pages) {
                    const auto batch = read_batch(page, page_size);
                    const auto source_rows = batch.value("rows", Json::array());
                    if (!source_rows.is_array()) continue;
                    for (std::size_t index = 0; index < source_rows.size(); ++index)
                        loaded_rows.emplace(page + index, source_rows.at(index));
                }
                for (const auto source_offset : requested_offsets) {
                    const auto row = loaded_rows.find(source_offset);
                    if (row != loaded_rows.end()) cached_rows.push_back(row->second);
                }
                if (columns.is_array() && !columns.empty()) {
                    for (auto &row : cached_rows) {
                        if (!row.is_object()) continue;
                        Json projected = Json::object();
                        for (const auto &column : columns) {
                            const auto name = column.value("name", std::string{});
                            if (!name.empty() && row.contains(name)) projected[name] = row.at(name);
                        }
                        row = std::move(projected);
                    }
                }
                compact_result_rows(cached_rows);
                return Json{{"result_id", result_id}, {"columns", columns}, {"rows", cached_rows},
                            {"offset", 0}, {"limit", limit}, {"total_rows", cached_rows.size()},
                            {"returned_rows", cached_rows.size()}, {"mode", mode}, {"has_more", false}};
            }
            throw std::invalid_argument("result query requires page, sample, detail row keys, or Arrow predicates");
        }
    } catch (const std::exception &error) {
        // A published result that fails to decode must report the reader
        // error instead of being misreported as a missing result.
        const auto published = store.published_results();
        const auto found = std::any_of(published.begin(), published.end(), [&](const Json &entry) {
            return entry.value("result_id", std::string{}) == result_id;
        });
        if (found) throw std::runtime_error(std::string("result store query failed: ") + error.what());
    }
    throw std::invalid_argument("result not found in result store");
}

Json ProjectRuntimeManager::result_data(const std::string &session_id, const Json &request) const {
    const auto result_id = request.value("result_id", std::string{});
    if (result_id.empty()) throw std::invalid_argument("result_id is required");
    std::filesystem::path database_path;
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        database_path = iterator->second->get_database_path();
    }
    const ResultStore store(database_path);
    const auto descriptor = store.describe_result(result_id);
    if (descriptor.value("kind", std::string{}) == "json")
        return Json{{"result_id", result_id}, {"payload", store.read_json_payload(result_id)}};
    return result_query(session_id, request);
}

Json ProjectRuntimeManager::result_trace(const std::string &session_id, const Json &request) const {
    const auto trace_type = request.value("trace_type", std::string{"eic"});
    const std::unordered_map<std::string, std::pair<std::string, std::string>> trace_columns{
        {"eic", {"eic_rt", "eic_intensity"}},
        {"ms1", {"ms1_mz", "ms1_intensity"}},
        {"ms2", {"ms2_mz", "ms2_intensity"}}};
    const auto trace = trace_columns.find(trace_type);
    if (trace == trace_columns.end()) throw std::invalid_argument("unsupported trace_type");
    const auto result_id = request.value("result_id", std::string{});
    if (result_id.empty()) throw std::invalid_argument("result_id is required");
    const auto cache_key = session_id + "\n" + request.dump();
    {
        std::lock_guard lock(mutex_);
        const auto cached = decoded_trace_cache_.find(cache_key);
        if (cached != decoded_trace_cache_.end()) {
            const auto position = std::find(decoded_trace_cache_order_.begin(),
                                            decoded_trace_cache_order_.end(), cache_key);
            if (position != decoded_trace_cache_order_.end()) decoded_trace_cache_order_.erase(position);
            decoded_trace_cache_order_.push_back(cache_key);
            return cached->second;
        }
    }
    Json query = request;
    query["mode"] = "detail";
    query["columns"] = Json::array({"analysis", "name", "feature", "feature_component",
                                     trace->second.first, trace->second.second});
    const auto selected = result_query(session_id, query);
    Json traces = Json::array();
    for (const auto &row : selected.value("rows", Json::array())) {
        if (!row.is_object()) continue;
        Json rendered = Json::object();
        for (const auto &[name, value] : row.items()) {
            if (name == trace->second.first || name == trace->second.second)
                rendered[name] = detail::require_typed_trace_array(value);
            else rendered[name] = value;
        }
        traces.push_back(std::move(rendered));
    }
    Json response{{"result_id", result_id}, {"trace_type", trace_type},
                  {"traces", std::move(traces)}, {"returned_rows", selected.value("returned_rows", 0)}};
    const auto serialized_response_bytes = response.dump().size();
    if (serialized_response_bytes <= kDecodedTraceCacheBytes &&
        cache_key.size() <= kDecodedTraceCacheBytes - serialized_response_bytes) {
        const auto response_bytes = serialized_response_bytes + cache_key.size();
        std::lock_guard lock(mutex_);
        const auto existing = decoded_trace_cache_.find(cache_key);
        if (existing != decoded_trace_cache_.end()) {
            decoded_trace_cache_bytes_ -= std::min(decoded_trace_cache_bytes_,
                existing->second.dump().size() + cache_key.size());
            decoded_trace_cache_.erase(existing);
            const auto position = std::find(decoded_trace_cache_order_.begin(),
                                            decoded_trace_cache_order_.end(), cache_key);
            if (position != decoded_trace_cache_order_.end()) decoded_trace_cache_order_.erase(position);
        }
        while (!decoded_trace_cache_order_.empty() &&
               (decoded_trace_cache_.size() >= kDecodedTraceCacheEntries ||
                response_bytes > kDecodedTraceCacheBytes - decoded_trace_cache_bytes_)) {
            const auto oldest = std::move(decoded_trace_cache_order_.front());
            decoded_trace_cache_order_.pop_front();
            const auto entry = decoded_trace_cache_.find(oldest);
            if (entry == decoded_trace_cache_.end()) continue;
            decoded_trace_cache_bytes_ -= std::min(decoded_trace_cache_bytes_,
                entry->second.dump().size() + oldest.size());
            decoded_trace_cache_.erase(entry);
        }
        decoded_trace_cache_[cache_key] = response;
        decoded_trace_cache_order_.push_back(cache_key);
        decoded_trace_cache_bytes_ += response_bytes;
    }
    return response;
}

Json ProjectRuntimeManager::resolve_scoped_operation(const std::string &session_id, const std::string &operation_id,
    const std::string &node_id, const Json &scope, std::string &runtime_id,
    std::string &runtime_path, std::string &node_number, Json &node_parameters) const {
    if (!scope.is_object() || !scope.contains("path") || !scope.at("path").is_string() ||
        !scope.contains("iterations") || !scope.at("iterations").is_array())
        throw Error(ErrorCode::WorkflowValidation, "Scoped execution requires path and iterations");
    const auto path = scope.at("path").get<std::string>();
    const auto full_path = path.empty() ? std::string{} : path + "/node:" + node_id;
    const auto document = workflow_definition(session_id);
    const auto expanded = Workflow::from_json(document.at("workflow")).expand_subgraphs(operations_);
    const auto matches = [&](const WorkflowOperation &op) {
        return op.operation == operation_id && (path.empty() ? op.scope_path.empty() && op.id == node_id
                                                              : op.scope_path == full_path);
    };
    const auto &iterations = scope.at("iterations");
    for (const auto &loop : expanded.for_each_runtime) {
        const auto target = std::find_if(loop.operations.begin(), loop.operations.end(), matches);
        if (target == loop.operations.end()) continue;
        node_parameters = target->parameters.values;
        if (iterations.size() != 1 || !iterations.at(0).is_object() ||
            iterations.at(0).value("loop_path", std::string{}) != loop.scope_path ||
            !iterations.at(0).contains("index") || !iterations.at(0).at("index").is_number_integer() ||
            (!iterations.at(0).at("index").is_number_unsigned() && iterations.at(0).at("index").get<std::int64_t>() < 0))
            throw Error(ErrorCode::WorkflowValidation, "Select an iteration for " + loop.scope_path);
        const auto index = iterations.at(0).at("index").get<std::size_t>();
        const auto loop_inputs = resolve_workflow_inputs(session_id, expanded, loop.id, Json::object(), true);
        if (!loop_inputs.contains("items"))
            throw Error(ErrorCode::WorkflowValidation, "Run the upstream items source for " + loop.scope_path);
        auto items = loop_inputs.at("items");
        if (items.is_object() && items.contains("payload")) items = items.at("payload");
        const auto keys = workflow_for_each_keys(loop, items);
        if (index >= keys.size()) throw Error(ErrorCode::WorkflowValidation, "Selected iteration is out of range");
        if (iterations.at(0).contains("key") && iterations.at(0).at("key") != fingerprint::hash(keys[index]))
            throw Error(ErrorCode::WorkflowValidation, "Selected iteration key has changed; rerun the loop");
        Workflow body = expanded;
        body.operations.clear();
        body.connections.clear();
        std::map<std::string, std::string> ids;
        for (const auto &op : loop.operations) {
            auto scoped = workflow_iteration_operation(op, index, keys[index]);
            ids[op.id] = scoped.id;
            if (op.id == target->id) {
                runtime_id = scoped.id;
                runtime_path = scoped.scope_path;
                node_number = scoped.node_number;
            }
            body.operations.push_back(std::move(scoped));
        }
        for (auto edge : loop.connections) {
            edge.source_operation = ids.at(edge.source_operation);
            edge.target_operation = ids.at(edge.target_operation);
            body.connections.push_back(std::move(edge));
        }
        for (auto input = loop.inputs.begin(); input != loop.inputs.end(); ++input)
            for (const auto &endpoint : input.value())
                body.connections.push_back({loop.id, "input:" + input.key(),
                    ids.at(endpoint.at("operation_id").get<std::string>()), endpoint.at("target_port").get<std::string>()});
        Json boundary = {{"input:item", items.at(index)}, {"input:index", index}, {"input:key", keys[index]}};
        for (auto input = loop.inputs.begin(); input != loop.inputs.end(); ++input) {
            if (input.key() == "item" || input.key() == "index" || input.key() == "key") continue;
            if (!loop_inputs.contains(input.key()))
                throw Error(ErrorCode::WorkflowValidation, "Missing loop capture: " + input.key());
            boundary["input:" + input.key()] = loop_inputs.at(input.key());
        }
        return resolve_workflow_inputs(session_id, body, runtime_id, Json{{loop.id, boundary}}, true);
    }
    const auto target = std::find_if(expanded.operations.begin(), expanded.operations.end(), matches);
    if (target == expanded.operations.end() || !iterations.empty())
        throw Error(ErrorCode::WorkflowValidation, "Scoped node or iteration not found: " + full_path);
    runtime_id = target->id;
    runtime_path = target->scope_path;
    node_number = target->node_number;
    node_parameters = target->parameters.values;
    return resolve_workflow_inputs(session_id, expanded, runtime_id, Json::object(), true);
}

Json ProjectRuntimeManager::resolve_workflow_inputs(const std::string &session_id,
                                                    const std::string &operation_id,
                                                    const Json &current_results) const {
    if (operation_id.empty()) throw std::invalid_argument("operation_id is required");
    const auto definition = workflow_definition(session_id);
    const auto workflow = Workflow::from_json(definition.at("workflow"));
    return resolve_workflow_inputs(session_id, workflow, operation_id, current_results);
}

Json ProjectRuntimeManager::resolve_workflow_inputs(const std::string &session_id,
                                                    const Workflow &workflow,
                                                    const std::string &operation_id,
                                                    const Json &current_results, bool current_revision_only) const {
    timing::Scope timing_scope("resolve_inputs");
    if (operation_id.empty()) throw std::invalid_argument("operation_id is required");
    std::optional<Json> inventory;
    const auto project_snapshot = [&]() {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        return std::make_pair(iterator->second, project_folder_locks_.at(session_id));
    }();
    const auto &project = project_snapshot.first;
    std::map<std::tuple<std::string, std::string, int>, bool> validity;
    const auto valid_producer = [&](const Json &result, int revision) {
        if (!current_revision_only) return true;
        const auto producer = result.value("producer_instance", std::string{});
        const auto path = result.value("scope_path", std::string{});
        const auto key = std::make_tuple(producer, path, revision);
        const auto found = validity.find(key);
        if (found != validity.end()) return found->second;
        const bool valid = project->workflow_result_is_current(producer, path, revision, *operations_);
        validity.emplace(key, valid);
        return valid;
    };
    const ResultStore store(project->get_database_path());
    const auto materialize_json_artifact = [&store](Json artifact) {
        if (!artifact.is_object()) return artifact;
        const auto result_id = artifact.value("result_id", std::string{});
        const auto representation = artifact.value("representation",
                                                   artifact.value("kind", std::string{}));
        if (result_id.empty() || representation != "json") return artifact;
        const auto payload = artifact.find("payload");
        const auto format = artifact.value("format", std::string{});
        if (format == "array-segments") {
            artifact["payload"] = store.read_json_payload(result_id);
        } else if (payload == artifact.end() || payload->is_string()) {
            try {
                artifact["payload"] = store.read_json_payload(result_id);
            } catch (...) {
                // Keep the reference intact when the result is unavailable;
                // downstream validation will report the missing payload.
            }
        }
        // Typed multidimensional arrays are stored in row-major order. Restore
        // their declared dimensions for operations consuming nested arrays.
        const auto descriptor = store.describe_result_metadata(result_id).value("artifact", Json::object());
        if (descriptor.value("shape", std::string{}) == "array" && descriptor.contains("dimensions") &&
            descriptor.at("dimensions").size() > 1 && artifact.contains("payload") && artifact.at("payload").is_array()) {
            const auto &flat = artifact.at("payload");
            std::size_t offset = 0;
            const auto reshape = [&](const auto &self, std::size_t depth) -> Json {
                if (depth == descriptor.at("dimensions").size()) return flat.at(offset++);
                Json result = Json::array();
                const auto count = descriptor.at("dimensions").at(depth).get<std::size_t>();
                for (std::size_t i = 0; i < count; ++i) result.push_back(self(self, depth + 1));
                return result;
            };
            auto nested = reshape(reshape, 0);
            artifact["payload"] = std::move(nested);
        }
        return artifact;
    };
    const auto table_reference = [](const Json &descriptor, const WorkflowConnection &connection) {
        const auto result_id = descriptor.value("result_id", std::string{});
        if (result_id.empty())
            throw Error(ErrorCode::WorkflowValidation,
                        "Table result has no result_id for connection " +
                        connection.source_operation + "." + connection.source_port);
        return Json{{"$result_ref", result_id}, {"result_id", result_id},
                    {"result_ref", "result:" + result_id},
                    {"output_port_id", connection.source_port},
                    {"contract_id", descriptor.value("contract_id", std::string{})},
                    {"producer_operation", descriptor.value("producer_operation", std::string{})},
                    {"producer_instance", descriptor.value("producer_instance", connection.source_operation)}};
    };
    Json resolved = Json::object();
    const auto accepts_many = [&](const std::string &target_port) {
        if (target_port.rfind("parameter:", 0) == 0 || !operations_) return false;
        const auto instance = std::find_if(workflow.operations.begin(), workflow.operations.end(),
            [&](const WorkflowOperation &candidate) { return candidate.id == operation_id; });
        if (instance == workflow.operations.end()) return false;
        const auto *operation = operations_->find(instance->operation);
        if (!operation) return false;
        const auto &ports = operation->definition().input_ports;
        const auto port = std::find_if(ports.begin(), ports.end(), [&](const auto &candidate) {
            return candidate.id == target_port;
        });
        return port != ports.end() && port->cardinality == "many";
    };
    const auto assign_input = [&](const std::string &target_port, Json value) {
        if (accepts_many(target_port)) {
            if (!resolved.contains(target_port)) resolved[target_port] = Json::array();
            resolved[target_port].push_back(std::move(value));
        } else {
            resolved[target_port] = std::move(value);
        }
    };
    for (const auto &connection : workflow.connections) {
        if (connection.target_operation != operation_id) continue;
        const auto source = current_results.find(connection.source_operation);
        if (source != current_results.end() && source->is_object()) {
            const auto output = source->find(connection.source_port);
            if (output != source->end()) {
                if (connection.target_port.rfind("parameter:", 0) == 0 && output->is_object() &&
                    output->contains("result_id")) {
                    const auto result_id = output->value("result_id", std::string{});
                    const auto descriptor = store.describe_result_metadata(result_id);
                    const auto kind = descriptor.value(
                        "representation", descriptor.value("kind", std::string{}));
                    if (kind == "table")
                        assign_input(connection.target_port, table_reference(descriptor, connection));
                    else if (kind == "json")
                        assign_input(connection.target_port, store.read_json_payload(result_id));
                    else
                        assign_input(connection.target_port, *output);
                } else {
                    const auto target = std::find_if(workflow.operations.begin(), workflow.operations.end(),
                        [&](const WorkflowOperation &op) { return op.id == operation_id; });
                    const auto *target_definition = target != workflow.operations.end() && operations_
                        ? operations_->find(target->operation) : nullptr;
                    const bool variable_write = target_definition &&
                        target_definition->definition().operation_role == "variable" &&
                        target_definition->definition().variable_action == "set";
                    const bool array_append = target != workflow.operations.end() &&
                        target->operation.rfind("streamfind.array_operations.append_", 0) == 0;
                    const bool loop_capture = target != workflow.operations.end() &&
                        target->control.is_object() && target->control.contains("for_each_call_id") &&
                        connection.target_port != "items";
                    if (array_append || loop_capture || variable_write)
                        assign_input(connection.target_port, *output);
                    else
                        assign_input(connection.target_port, materialize_json_artifact(*output));
                }
                continue;
            }
        }
        const Json *selected = nullptr;
        Json variable_reference;
        const auto source_node = std::find_if(workflow.operations.begin(), workflow.operations.end(),
            [&](const WorkflowOperation &op) { return op.id == connection.source_operation; });
        const auto *source_operation = source_node != workflow.operations.end() && operations_
            ? operations_->find(source_node->operation) : nullptr;
        if (source_operation && source_operation->definition().operation_role == "variable") {
            const auto source_path = source_node->scope_path;
            const auto marker = source_path.rfind("/node:");
            const auto local_id = marker == std::string::npos ? connection.source_operation : source_path.substr(marker + 6);
            const auto bindings = [&] {
                std::lock_guard lock(mutex_);
                return projects_.at(session_id)->get_workflow_variable_outputs();
            }();
            for (auto it = bindings.rbegin(); it != bindings.rend(); ++it) {
                if (it->value("node_id", std::string{}) != local_id ||
                    it->value("scope_path", std::string{}) != source_path) continue;
                if (it->value("name", std::string{}) !=
                    source_node->parameters.values.value("name", std::string{})) continue;
                const auto ids = it->value("output_result_ids", Json::object());
                const auto result_id = ids.value(connection.source_port, std::string{});
                if (result_id.empty()) break;
                const auto published_results = result_inventory(session_id);
                const auto published = std::find_if(published_results.begin(), published_results.end(), [&](const Json &entry) {
                    if (entry.value("result_id", std::string{}) != result_id ||
                        entry.value("status", std::string{}) != "published") return false;
                    const auto revision = entry.find("workflow_revision");
                    if (revision == entry.end()) return false;
                    try {
                        const int version = revision->is_number_integer() ? revision->get<int>() :
                            std::stoi(revision->get<std::string>());
                        return version <= workflow.version && valid_producer(entry, version) &&
                            (!current_revision_only || project->workflow_result_is_current(
                                source_node->id, source_path, version, *operations_));
                    } catch (...) { return false; }
                });
                if (published != published_results.end()) {
                    variable_reference = *published;
                    selected = &variable_reference;
                }
                break;
            }
        }
        int selected_revision = -1;
        std::string selected_created_at;
        std::string selected_id;
        if (!inventory) inventory = current_revision_only ? result_inventory(session_id) : current_result_inventory(session_id);
        for (const auto &result : *inventory) {
            if (selected == &variable_reference) break;
            if (result.value("producer_instance", std::string{}) != connection.source_operation ||
                result.value("status", std::string{}) != "published") continue;
            const auto port = result.value("output_port", result.value("output_port_id",
                result.value("contract_id", std::string{})));
            const bool port_matches = port == connection.source_port ||
                (port.size() > connection.source_port.size() + 1 &&
                 port.ends_with("#" + connection.source_port));
            if (!port_matches) continue;
            int revision = -1;
            try {
                const auto value = result.find("workflow_revision");
                if (value == result.end()) continue;
                revision = value->is_number_integer() ? value->get<int>() : std::stoi(value->get<std::string>());
            } catch (...) { continue; }
            if (revision > workflow.version) continue;
            if (!valid_producer(result, revision)) continue;
            const auto created_at = result.value("created_at", std::string{});
            const auto result_id = result.value("result_id", std::string{});
            if (revision < selected_revision ||
                (revision == selected_revision &&
                 (created_at < selected_created_at ||
                  (created_at == selected_created_at && result_id <= selected_id)))) continue;
            selected = &result;
            selected_revision = revision;
            selected_created_at = created_at;
            selected_id = result_id;
        }
        if (!selected && current_revision_only)
            throw Error(ErrorCode::WorkflowValidation, "Missing published input " + connection.target_port +
                        " from " + connection.source_operation + "." + connection.source_port +
                        " for scoped node " + operation_id + ". Run its upstream node in this scope first.");
        if (!selected)
            throw Error(ErrorCode::WorkflowValidation,
                        "No published result for connection " +
                        connection.source_operation + "." + connection.source_port);
        if (connection.target_port.rfind("parameter:", 0) == 0) {
            const auto representation = selected->value(
                "representation", selected->value("kind", std::string{}));
            if (representation == "table") {
                assign_input(connection.target_port, table_reference(*selected, connection));
            } else if (representation == "json") {
                const auto payload = selected->find("payload");
                if (payload != selected->end() && !payload->is_null())
                    assign_input(connection.target_port, *payload);
                else
                    assign_input(connection.target_port, store.read_json_payload(
                        selected->value("result_id", std::string{})));
            } else {
                assign_input(connection.target_port, nullptr);
            }
        } else {
            const auto target = std::find_if(workflow.operations.begin(), workflow.operations.end(),
                [&](const WorkflowOperation &op) { return op.id == operation_id; });
            const auto *target_definition = target != workflow.operations.end() && operations_
                ? operations_->find(target->operation) : nullptr;
            const bool variable_write = target_definition &&
                target_definition->definition().variable_action == "set";
            const bool preserve_reference = target != workflow.operations.end() &&
                (target->operation.rfind("streamfind.array_operations.append_", 0) == 0 ||
                 (target->control.is_object() && target->control.contains("for_each_call_id") &&
                  connection.target_port != "items"));
            if (preserve_reference || variable_write) assign_input(connection.target_port, *selected);
            else assign_input(connection.target_port, materialize_json_artifact(*selected));
        }
    }
    return resolved;
}

Json ProjectRuntimeManager::data_proxy(const std::string &session_id,
                                       const data_proxy::Envelope &request) const {
    request.validate();
    if (request.session_id != session_id)
        throw std::invalid_argument("data-proxy session does not match the request path");
    const auto method = request.payload.value("method", std::string{});
    std::unique_lock publication_lock(publication_mutex_, std::defer_lock);
    if (method == "allocate_result" || method == "publish_result" || method == "abort_result")
        publication_lock.lock();
    const bool measure_allocation = detail::result_timing_log_enabled() && method == "allocate_result";
    const auto allocation_start = measure_allocation ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    std::unique_lock lock(mutex_);
    const auto allocation_locked = measure_allocation ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    if (method == "cancellation_status") {
        const auto worker = active_workers_.find(session_id);
        const auto active_run = active_worker_run_ids_.find(session_id);
        if (worker == active_workers_.end() || !worker->second ||
            worker->second->metadata().operation_id != request.operation_id ||
            active_run == active_worker_run_ids_.end() || request.run_id != active_run->second)
            throw std::invalid_argument("cancellation status request does not match the active worker");
        const auto cancellation = operation_cancellations_.find(session_id);
        const auto workflow_cancellation = workflow_cancellations_.find(session_id);
        const bool cancelled = (cancellation != operation_cancellations_.end() && cancellation->second && cancellation->second->load()) ||
            (workflow_cancellation != workflow_cancellations_.end() && workflow_cancellation->second && workflow_cancellation->second->load());
        return data_proxy::response(request, {{"cancelled", cancelled}}).to_json();
    }
    ResultStore store(iterator->second->get_database_path());
    if (method == "describe_result") {
        const auto result_id = request.payload.value("result_id", std::string{});
        if (result_id.empty()) throw std::invalid_argument("describe_result requires result_id");
        return data_proxy::response(request, store.describe_result(result_id)).to_json();
    }
    if (method == "read_result_range") {
        const auto result_id = request.payload.value("result_id", std::string{});
        if (result_id.empty()) throw std::invalid_argument("read_result_range requires result_id");
        const auto offset = request.payload.value("offset", std::uintmax_t{0});
        const auto length = request.payload.value("length", std::uintmax_t{0});
        return data_proxy::response(request, store.read_result_range(result_id, offset, length)).to_json();
    }
    const auto lease_key = session_id + ":" + request.lease_id;
    if (method == "allocate_result") {
        const auto result_id = request.payload.value("result_id", std::string{});
        const auto run_id = request.payload.value("run_id", request.run_id);
        const auto format = request.payload.value("format", std::string{});
        const auto extension = request.payload.value("extension", format);
        if (result_id.empty() || run_id.empty() || format.empty())
            throw std::invalid_argument("allocate_result requires result_id, run_id, and format");
        if (run_id != request.run_id)
            throw std::invalid_argument("result lease run_id does not match the active worker");
        const auto worker_iterator = active_workers_.find(session_id);
        const auto active_run = active_worker_run_ids_.find(session_id);
        if (worker_iterator == active_workers_.end() || !worker_iterator->second ||
            active_run == active_worker_run_ids_.end() || request.run_id != active_run->second)
            throw std::runtime_error("no active worker owns this result lease");
        const auto worker_process = worker_iterator->second;
        const auto worker = worker_process->metadata();
        if (worker.state != "running" || worker.operation_id != request.operation_id)
            throw std::invalid_argument("result lease request does not match the active worker");
        const auto lease_id = detail::create_data_proxy_lease_id();
        const auto store_start = measure_allocation ? std::chrono::steady_clock::now() :
            std::chrono::steady_clock::time_point{};
        lock.unlock();
        auto lease = store.allocate(run_id, result_id, format, extension);
        const auto store_done = measure_allocation ? std::chrono::steady_clock::now() :
            std::chrono::steady_clock::time_point{};
        lock.lock();
        const auto still_active = active_worker_run_ids_.find(session_id);
        if (still_active == active_worker_run_ids_.end() || still_active->second != run_id ||
            !projects_.contains(session_id)) {
            lock.unlock();
            store.abort(lease);
            throw std::runtime_error("result allocation no longer belongs to an active run");
        }
        lease.owner_session_id = session_id;
        lease.owner_operation_id = request.operation_id;
        lease.owner_worker_id = worker.id;
        lease.schema = request.payload.value("schema", Json::array());
        data_proxy_leases_[session_id + ":" + lease_id] = lease;
        WorkerHandleGrant grant;
        grant.session_id = session_id;
        grant.run_id = run_id;
        grant.operation_id = request.operation_id;
        grant.result_id = result_id;
        grant.lease_id = lease_id;
        grant.access = WorkerHandleAccess::WriteOnly;
        grant.expires_at = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        const auto source_handle = static_cast<std::uintptr_t>(lease.writer->native_handle());
        lock.unlock();
        try {
            worker_process->transfer_handle(std::move(grant), source_handle);
        } catch (...) {
            lock.lock();
            const auto failed_lease = data_proxy_leases_.find(session_id + ":" + lease_id);
            if (failed_lease != data_proxy_leases_.end()) {
                store.abort(failed_lease->second);
                data_proxy_leases_.erase(failed_lease);
            }
            throw;
        }
        if (measure_allocation) {
            const auto done = std::chrono::steady_clock::now();
            const auto ns = [](auto duration) {
                return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
            };
            detail::append_result_timing_log(Json{{"event", "workflow.result_allocate"},
                {"session_id", session_id}, {"run_id", request.run_id}, {"result_id", result_id},
                {"lock_wait_ns", ns(allocation_locked - allocation_start)},
                {"store_allocate_ns", ns(store_done - store_start)},
                {"handle_transfer_and_setup_ns", ns(done - store_done)},
                {"duration_ns", ns(done - allocation_start)}});
        }
        return data_proxy::response(request, { {"lease_id", lease_id}, {"result_id", result_id},
                                                {"run_id", run_id}, {"format", format},
                                                {"storage", "published"},
                                                {"capabilities", {"write_handle", "publish"}} }).to_json();
    }
    if (method == "publish_result") {
        if (request.lease_id.empty()) throw std::invalid_argument("publish_result requires lease_id");
        const auto lease_iterator = data_proxy_leases_.find(lease_key);
        if (lease_iterator == data_proxy_leases_.end()) throw std::invalid_argument("result lease not found");
        const auto active_worker = active_workers_.find(session_id);
        if (lease_iterator->second.run_id != request.run_id ||
            lease_iterator->second.owner_operation_id != request.operation_id ||
            active_worker == active_workers_.end() || !active_worker->second ||
            active_worker->second->metadata().id != lease_iterator->second.owner_worker_id)
            throw std::invalid_argument("result publication request does not own this lease");
        const auto metadata = request.payload.value("metadata", Json::object());
        if (!metadata.is_object()) throw std::invalid_argument("result metadata must be an object");
        // Keep the lease registered until publication succeeds so failed-run
        // cleanup can still abort it. The publication mutex protects its lifetime.
        const auto lease = lease_iterator->second;
        lock.unlock();
        timing::Collector publish_timings;
        Json manifest;
        {
            timing::Activation activation(detail::result_timing_log_enabled() ? &publish_timings : nullptr);
            timing::Scope publish_scope("store_publish");
            manifest = store.publish(lease, metadata);
        }
        if (detail::result_timing_log_enabled())
            detail::append_result_timing_log(Json{{"event", "workflow.result_publish"},
                {"session_id", session_id}, {"run_id", request.run_id},
                {"operation", request.operation_id}, {"instance", request.operation_instance},
                {"result_id", manifest.value("result_id", std::string{})},
                {"timings", publish_timings.to_json()}});
        lock.lock();
        data_proxy_leases_.erase(lease_key);
        lock.unlock();
        return data_proxy::response(request, manifest).to_json();
    }
    if (method == "abort_result") {
        if (request.lease_id.empty()) throw std::invalid_argument("abort_result requires lease_id");
        const auto lease_iterator = data_proxy_leases_.find(lease_key);
        if (lease_iterator == data_proxy_leases_.end()) throw std::invalid_argument("result lease not found");
        const auto active_worker = active_workers_.find(session_id);
        if (lease_iterator->second.run_id != request.run_id ||
            lease_iterator->second.owner_operation_id != request.operation_id ||
            active_worker == active_workers_.end() || !active_worker->second ||
            active_worker->second->metadata().id != lease_iterator->second.owner_worker_id)
            throw std::invalid_argument("result abort request does not own this lease");
        // Filesystem cleanup can recurse through a result staging directory and
        // can block on Windows while an inherited/duplicated handle is being
        // released.  Do not hold the project manager mutex across that work:
        // health, workflow snapshots, and unrelated project requests must not
        // become hostage to a failed output cleanup.
        auto lease = std::move(lease_iterator->second);
        data_proxy_leases_.erase(lease_iterator);
        lock.unlock();
        store.abort(lease);
        return data_proxy::response(request, {{"lease_id", request.lease_id}, {"state", "aborted"}}).to_json();
    }
    if (method == "lease_result_input") {
        const auto result_id = request.payload.value("result_id", std::string{});
        if (result_id.empty()) throw std::invalid_argument("lease_result_input requires result_id");
        const auto worker_iterator = active_workers_.find(session_id);
        const auto active_run = active_worker_run_ids_.find(session_id);
        if (worker_iterator == active_workers_.end() || !worker_iterator->second ||
            active_run == active_worker_run_ids_.end() || request.run_id != active_run->second)
            throw std::runtime_error("no active worker can receive the result input");
        const auto worker_process = worker_iterator->second;
        const auto worker = worker_process->metadata();
        if (worker.state != "running" || worker.operation_id != request.operation_id ||
            request.run_id.empty())
            throw std::invalid_argument("result input request does not match the active worker");
        auto reader = store.open_published_result(result_id);
        const auto read_lease_id = detail::create_data_proxy_lease_id();
        WorkerHandleGrant grant;
        grant.session_id = session_id;
        grant.run_id = request.run_id;
        grant.operation_id = request.operation_id;
        grant.result_id = result_id;
        grant.lease_id = read_lease_id;
        grant.access = WorkerHandleAccess::ReadOnly;
        grant.expires_at = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        const auto source_handle = static_cast<std::uintptr_t>(reader->native_handle());
        lock.unlock();
        worker_process->transfer_handle(std::move(grant), source_handle);
        return data_proxy::response(request, {{"result_id", result_id},
            {"lease_id", read_lease_id}, {"format", "arrow-ipc-file"},
            {"capabilities", {"read_handle"}}}).to_json();
    }
    if (method == "count_rows") {
        const auto result_ref = request.payload.value("result_ref", std::string{});
        constexpr std::string_view prefix = "result:";
        if (!result_ref.starts_with(prefix) || result_ref.size() == prefix.size())
            throw std::invalid_argument("count_rows requires a published Arrow result_ref");
        const auto result_id = result_ref.substr(prefix.size());
        const auto descriptor = store.describe_result(result_id);
        if (descriptor.value("state", std::string{}) != "published" ||
            descriptor.value("kind", std::string{}) != "table" ||
            (descriptor.value("format", std::string{}) != "arrow-ipc-file" &&
             descriptor.value("format", std::string{}) != "table-segments"))
            throw std::invalid_argument("result_ref does not identify a published Arrow table: " + result_id);
        return data_proxy::response(
            request, {{"row_count", descriptor.value("row_count", std::uint64_t{0})}}).to_json();
    }
    throw std::invalid_argument("unsupported data-proxy method: " + method);
}

Json ProjectRuntimeManager::result_cache_lookup(const std::string &session_id, const Json &request) const {
    std::lock_guard lock(mutex_);
    const auto iterator = projects_.find(session_id);
    if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
    const auto computation_key = request.value("computation_key", std::string{});
    if (computation_key.empty()) throw std::invalid_argument("computation_key is required");
    const ResultStore store(iterator->second->get_database_path());
    const auto inspection = store.inspect(false, false);
    const auto results = inspection.status == ResultStoreStatus::ready
                             ? store.find_cached_results(computation_key)
                             : Json::array();
    return Json{{"hit", !results.empty()},
                {"computation_key", computation_key},
                {"result_store", inspection.to_json()},
                {"results", results},
                {"result", results.empty() ? Json(nullptr) : results.front()}};
}

std::string ProjectRuntimeManager::set_workflow_state(const std::string &session_id, const std::string &state) {
    std::lock_guard lock(mutex_);
    if (projects_.find(session_id) == projects_.end()) throw std::invalid_argument("project session not found");
    static const std::set<std::string> valid_states{"idle", "validated", "queued", "running", "cancelling", "completed", "failed", "cancelled"};
    if (!valid_states.contains(state)) throw std::invalid_argument("invalid workflow state");
    workflow_states_[session_id] = state;
    return state;
}

std::string ProjectRuntimeManager::start_workflow(const std::string &session_id,
                                                  const std::string &execution_mode,
                                                  const Json &admission_context) {
    if (execution_mode != "detailed" && execution_mode != "pipeline")
        throw std::invalid_argument("execution_mode must be detailed or pipeline");
    Project *project = nullptr;
    std::thread completed_worker;
    {
        std::lock_guard lock(mutex_);
        const auto worker = workflow_workers_.find(session_id);
        if (worker != workflow_workers_.end() && worker->second.joinable()) {
            const auto state = workflow_states_.find(session_id);
            if (state != workflow_states_.end() &&
                (state->second == "queued" || state->second == "running" || state->second == "cancelling"))
                throw std::invalid_argument("workflow is already running");
            completed_worker = std::move(worker->second);
            workflow_workers_.erase(worker);
        }
    }
    if (completed_worker.joinable()) completed_worker.join();
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        if (operation_cancellations_.contains(session_id))
            throw std::invalid_argument("an operation is already running for this project");
        if (const auto operation = operation_runs_.find(session_id); operation != operation_runs_.end() &&
            (operation->second.value("state", "") == "queued" || operation->second.value("state", "") == "running" ||
             operation->second.value("state", "") == "cancelling"))
            throw std::invalid_argument("an operation is already running for this project");
        const auto workflow = workflow_definitions_.at(session_id);
        workflow.validate(*operations_);
        const auto execution_workflow = workflow.expand_subgraphs(operations_);
        if (admission_context.contains("schedule_id")) {
            const auto configuration = iterator->second->get_configuration();
            const auto scheduler = configuration.value("scheduler", Json::object());
            if (!scheduler.value("enabled", false))
                throw std::invalid_argument("project scheduler is disabled");
            const auto scheduler_state = iterator->second->get_scheduler_state().value("scheduler", Json(nullptr));
            const auto scheduled_definition = scheduler_state.is_object() &&
                scheduler_state.contains("definition") && scheduler_state.at("definition").is_string()
                ? Json::parse(scheduler_state.at("definition").get<std::string>()) : Json::object();
            if (scheduler_state.is_null() ||
                scheduler_state.value("lifecycle", std::string{}) != "active" ||
                std::stoll(scheduler_state.value("generation", std::string{"0"})) !=
                    admission_context.value("schedule_generation", std::int64_t{0}) ||
                scheduled_definition.value("execution_mode", std::string{}) != execution_mode ||
                admission_context.value("schedule_generation", std::int64_t{0}) < 1 ||
                admission_context.value("occurrence_key", std::string{}).empty() ||
                admission_context.value("attempt", 0) < 1)
                throw std::invalid_argument("schedule is disabled, stale, or no longer matches the saved workflow");
        }
        workflow_states_[session_id] = "queued";
        {
            std::lock_guard cache_lock(result_cache_mutex_);
        }
        clear_decoded_trace_cache_locked();
        workflow_execution_modes_[session_id] = execution_mode;
        workflow_progress_[session_id] = Json{{"completed", 0}, {"total", execution_workflow.operations.size()}, {"current_step", 0}};
        workflow_operation_steps_[session_id].clear();
        for (std::size_t index = 0; index < execution_workflow.operations.size(); ++index)
            workflow_operation_steps_[session_id][execution_workflow.operations[index].id] = index;
        auto cancellation = std::make_shared<std::atomic_bool>(false);
        workflow_cancellations_[session_id] = cancellation;
        project = iterator->second.get();
        const auto launch_id = admission_context.value("launch_id", detail::create_operation_run_id());
        workflow_progress_[session_id]["launch_id"] = launch_id;
        try {
            Json admission{{"workflow_revision", workflow.version},
                {"definition_revision", workflow.definition_revision},
                {"workflow_id", workflow.workflow_id}, {"execution_mode", execution_mode},
                {"trigger_kind", admission_context.value("trigger_kind", std::string{"manual"})},
                {"launch_id", launch_id},
                {"progress", Json{{"completed", 0}, {"total", execution_workflow.operations.size()},
                                   {"current_step", 0}, {"launch_id", launch_id}}}};
            for (const auto *field : {"schedule_id", "schedule_generation", "occurrence_key", "attempt"})
                if (admission_context.contains(field)) admission[field] = admission_context.at(field);
            const auto admission_result = WorkflowExecutionManager(*project).create(admission);
            if (admission_result.value("already_accepted", false)) {
                workflow_states_[session_id] = admission_result.value("status", std::string{"queued"});
                workflow_cancellations_.erase(session_id);
                workflow_progress_[session_id]["launch_id"] = admission_result.value("launch_id", launch_id);
                return "already_accepted";
            }
        } catch (...) {
            workflow_states_[session_id] = "failed";
            workflow_cancellations_.erase(session_id);
            workflow_progress_[session_id]["error"] = "Could not persist workflow admission";
            throw;
        }
        try {
        workflow_workers_[session_id] = std::thread([this, session_id, project, cancellation, workflow, execution_mode] {
            std::vector<std::string> run_result_ids;
            const auto persist_terminal = [project](bool cancelled) {
                try {
                    WorkflowExecutionManager execution(*project);
                    const auto state = execution.current().value("status", std::string{});
                    if (state == "queued") {
                        if (cancelled) execution.transition(ExecutionState::cancelled);
                        else {
                            execution.transition(ExecutionState::running);
                            execution.transition(ExecutionState::failed);
                        }
                    }
                    else if (state == "running") {
                        if (cancelled) execution.transition(ExecutionState::cancelling);
                        execution.transition(cancelled ? ExecutionState::cancelled : ExecutionState::failed);
                    } else if (state == "cancelling") {
                        execution.transition(ExecutionState::cancelled);
                    }
                } catch (...) {}
            };
            const auto register_pipeline_results = [&]() {
                std::string errors;
                if (execution_mode != "pipeline") return errors;
                try {
                    const ResultStore result_store(project->get_database_path());
                    std::vector<Json> manifests;
                    manifests.reserve(run_result_ids.size());
                    for (const auto &result_id : run_result_ids) {
                        try {
                            manifests.push_back(result_store.describe_result_metadata(result_id));
                        } catch (const std::exception &error) {
                            if (!errors.empty()) errors += "; ";
                            errors += result_id + ": " + error.what();
                        }
                    }
                    if (errors.empty())
                        project->register_result_manifests(manifests);
                } catch (const std::exception &error) {
                    if (!errors.empty()) errors += "; ";
                    errors += error.what();
                }
                return errors;
            };
            try {
                if (cancellation->load()) {
                    persist_terminal(true);
                    set_workflow_state(session_id, "cancelled");
                    std::lock_guard lock(mutex_);
                    workflow_cancellations_.erase(session_id);
                    return;
                }
                set_workflow_state(session_id, "running");
                const auto worker_workflow = project->get_workflow().to_json();
                std::shared_ptr<WorkerProcess> workflow_worker;
                // Remove the supervisor before releasing it. Its destructor may
                // wait for process termination, so do not hold the manager lock.
                const auto release_worker = [this, &session_id, &workflow_worker](void *) {
                    {
                        std::lock_guard lock(mutex_);
                        active_workers_.erase(session_id);
                        active_worker_run_ids_.erase(session_id);
                    }
                    workflow_worker.reset();
                };
                std::unique_ptr<void, decltype(release_worker)> worker_guard(
                    reinterpret_cast<void *>(1), release_worker);
                const bool measure = detail::result_timing_log_enabled();
                timing::Collector workflow_timings;
                timing::Activation workflow_activation(measure ? &workflow_timings : nullptr);
                OperationRunner runner = [this, session_id, project, execution_mode, measure,
                                          &run_result_ids, &workflow_worker, &worker_workflow, cancellation](const std::string &operation,
                                                                        const Json &parameters,
                                                                        const std::string &instance,
                                                                        const Json &inputs,
                                                                        const std::string &computation_key,
                                                                        bool) {
                    const auto worker_run_id = detail::create_operation_run_id();
                    timing::Collector step_timings;
                    timing::Activation step_activation(measure ? &step_timings : nullptr);
                    const auto step_start = std::chrono::steady_clock::now();
                    WorkerRequest request;
                    request.executable = configuration_path_.parent_path() /
#ifdef _WIN32
                        "streamfind-worker.exe";
#else
                        "streamfind-worker";
#endif
                    request.configuration = configuration_path_;
                    request.memory_limit_mb = detail::configured_worker_memory_limit_mb(configuration_path_);
                    request.service_port = service_port_;
                    request.session_id = session_id;
                    request.run_id = worker_run_id;
                    request.operation_id = operation;
                    request.operation_instance = instance;
                    request.computation_key = computation_key;
                    request.operation = operation;
                    request.measure = measure;
                    request.project_database_path = project->get_database_path();
                    // Send the canonical workflow snapshot held by the project.
                    // The project is updated by save_workflow before a run is
                    // scheduled, so this also prevents a stale manager copy
                    // from losing the required workflow schema metadata.
                    if (!workflow_worker) request.workflow = worker_workflow;
                    request.parameters = parameters;
                    request.inputs = inputs;
                    {
                        std::lock_guard lock(mutex_);
                        request.plugin_generation = plugin_snapshot_.value("generation", static_cast<std::uint64_t>(0));
                        request.plugin_versions = plugin_snapshot_.value("plugins", Json::array());
                    }
                    if (!workflow_worker) workflow_worker = std::make_shared<WorkerProcess>(WorkerRequest{},
                        [this, session_id](const WorkerMetadata &metadata, std::string_view type,
                                           std::string_view message, const Json &payload) {
                            if (type == "worker.started") {
                                if (operation_event_callback_) operation_event_callback_(session_id, metadata.operation_id, type, metadata.to_json());
                            } else if (type == "operation.log") {
                                if (operation_log_callback_) operation_log_callback_(session_id, payload.value("operation_id", ""), message);
                            } else if (operation_event_callback_ && type != "operation.started" &&
                                       type != "operation.completed" && type != "operation.failed") {
                                operation_event_callback_(session_id, payload.value("operation_id", ""), type, payload);
                            }
                        });
                    {
                        std::lock_guard lock(mutex_);
                        if (cancellation->load()) throw Error(ErrorCode::Cancelled, "Workflow cancelled");
                        active_workers_[session_id] = workflow_worker;
                        active_worker_run_ids_[session_id] = worker_run_id;
                    }
                    WorkerResult worker_result;
                    try {
                        timing::Scope worker_timing("worker_roundtrip");
                        worker_result = workflow_worker->run_step(std::move(request));
                    } catch (const std::exception &error) {
                        abort_worker_output_leases(session_id, worker_run_id);
                        const auto cleanup_error = detail::discard_failed_worker_results(
                            project->get_database_path(), worker_run_id);
                        std::lock_guard lock(mutex_);
                        active_workers_.erase(session_id);
                        active_worker_run_ids_.erase(session_id);
                        if (!cleanup_error.empty())
                            throw std::runtime_error(detail::append_cleanup_diagnostic(error.what(), cleanup_error));
                        throw;
                    } catch (...) {
                        abort_worker_output_leases(session_id, worker_run_id);
                        const auto cleanup_error = detail::discard_failed_worker_results(
                            project->get_database_path(), worker_run_id);
                        std::lock_guard lock(mutex_);
                        active_workers_.erase(session_id);
                        active_worker_run_ids_.erase(session_id);
                        if (!cleanup_error.empty())
                            throw std::runtime_error(detail::append_cleanup_diagnostic(
                                "unknown worker execution failure", cleanup_error));
                        throw;
                    }
                    abort_worker_output_leases(session_id, worker_run_id);
                    {
                        std::lock_guard lock(mutex_);
                        active_worker_run_ids_.erase(session_id);
                    }
                    if (worker_result.cancelled) {
                        const auto cleanup_error = detail::discard_failed_worker_results(
                            project->get_database_path(), worker_run_id);
                        throw Error(ErrorCode::Cancelled, detail::append_cleanup_diagnostic(
                            "Workflow worker cancelled", cleanup_error));
                    }
                    if (!worker_result.error.empty()) {
                        const auto cleanup_error = detail::discard_failed_worker_results(
                            project->get_database_path(), worker_run_id);
                        throw Error(ErrorCode::MethodExecution, detail::append_cleanup_diagnostic(
                            worker_result.error, cleanup_error));
                    }
                    const auto emitted = worker_result.result.value("emitted_results", Json::object());
                    if (emitted.is_object()) {
                        const ResultStore result_store(project->get_database_path());
                        std::vector<Json> manifests;
                        for (const auto &[output_port, reference] : emitted.items()) {
                            static_cast<void>(output_port);
                            if (!reference.is_object()) continue;
                            const auto result_id = reference.value("result_id", std::string{});
                            if (result_id.empty()) continue;
                            run_result_ids.push_back(result_id);
                            if (execution_mode == "detailed") {
                                timing::Scope describe_timing("describe_result");
                                manifests.push_back(result_store.describe_result_metadata(result_id));
                            }
                        }
                        if (execution_mode == "detailed") {
                            try {
                                timing::Scope registration_timing("register_results");
                                project->register_result_manifests(manifests);
                            } catch (...) {
                                const auto cleanup_error = detail::discard_failed_worker_results(
                                    project->get_database_path(), worker_run_id);
                                if (!cleanup_error.empty())
                                    throw std::runtime_error(detail::append_cleanup_diagnostic(
                                        "Could not register all operation outputs", cleanup_error));
                                throw;
                            }
                        }
                    }
                    if (measure) {
                        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - step_start).count();
                        detail::append_result_timing_log(Json{{"event", "workflow.step"},
                            {"session_id", session_id}, {"run_id", worker_run_id},
                            {"operation", operation}, {"instance", instance},
                            {"duration_ns", elapsed}, {"service", step_timings.to_json()},
                            {"worker", worker_result.timings}});
                    }
                    return worker_result.result;
                };
                const auto result = [&] {
                    timing::Scope run_timing("workflow_run");
                    return project->run_worker(session_id, *operations_, std::move(runner), cancellation.get());
                }();
                if (measure)
                    detail::append_result_timing_log(Json{{"event", "workflow.run"},
                        {"session_id", session_id}, {"timings", workflow_timings.to_json()}});
                if (workflow_worker) {
                    const auto finished = workflow_worker->finish();
                    if (operation_event_callback_)
                        operation_event_callback_(session_id, finished.worker.operation_id,
                            finished.error.empty() ? "worker.completed" : "worker.failed", finished.worker.to_json());
                    if (!finished.error.empty()) throw Error(ErrorCode::MethodExecution, finished.error);
                }
                if (execution_mode == "pipeline") {
                    const auto registration_errors = register_pipeline_results();
                    if (!registration_errors.empty())
                        throw std::runtime_error("pipeline results were retained but some could not be registered: " +
                                                 registration_errors);
                }
                set_workflow_state(session_id, result.value("status", std::string{"failed"}));
                if (operation_event_callback_) {
                    const auto status = result.value("status", std::string{"failed"});
                    const auto event_type = status == "completed" ? "workflow.completed"
                                           : status == "cancelled" ? "workflow.cancelled"
                                           : "workflow.failed";
                    operation_event_callback_(session_id, {}, event_type, Json{{"message", "Workflow execution finished."}});
                }
                std::lock_guard lock(mutex_);
                workflow_cancellations_.erase(session_id);
            } catch (const Error &error) {
                persist_terminal(error.code() == ErrorCode::Cancelled || cancellation->load());
                const auto registration_errors = register_pipeline_results();
                try { set_workflow_state(session_id, (error.code() == ErrorCode::Cancelled || cancellation->load()) ? "cancelled" : "failed"); } catch (...) {}
                if (operation_event_callback_)
                    operation_event_callback_(session_id, {}, (error.code() == ErrorCode::Cancelled || cancellation->load()) ? "workflow.cancelled" : "workflow.failed", Json{{"message", error.what()}});
                std::lock_guard lock(mutex_);
                workflow_cancellations_.erase(session_id);
                workflow_progress_[session_id]["error"] = error.what();
                if (!registration_errors.empty())
                    workflow_progress_[session_id]["result_registration_error"] = registration_errors;
            } catch (const std::exception &error) {
                persist_terminal(cancellation->load());
                const auto registration_errors = register_pipeline_results();
                try { set_workflow_state(session_id, cancellation->load() ? "cancelled" : "failed"); } catch (...) {}
                if (operation_event_callback_)
                    operation_event_callback_(session_id, {}, cancellation->load() ? "workflow.cancelled" : "workflow.failed", Json{{"message", error.what()}});
                std::lock_guard lock(mutex_);
                workflow_cancellations_.erase(session_id);
                workflow_progress_[session_id]["error"] = error.what();
                if (!registration_errors.empty())
                    workflow_progress_[session_id]["result_registration_error"] = registration_errors;
            } catch (...) {
                persist_terminal(false);
                const auto registration_errors = register_pipeline_results();
                try { set_workflow_state(session_id, "failed"); } catch (...) {}
                if (operation_event_callback_)
                    operation_event_callback_(session_id, {}, "workflow.failed", Json{{"message", "unknown workflow execution failure"}});
                std::lock_guard lock(mutex_);
                workflow_cancellations_.erase(session_id);
                workflow_progress_[session_id]["error"] = "unknown workflow execution failure";
                if (!registration_errors.empty())
                    workflow_progress_[session_id]["result_registration_error"] = registration_errors;
            }
        });
        } catch (const std::exception &error) {
            try {
                WorkflowExecutionManager execution(*project);
                execution.transition(ExecutionState::running);
                execution.transition(ExecutionState::failed);
            } catch (...) {}
            workflow_states_[session_id] = "failed";
            workflow_cancellations_.erase(session_id);
            workflow_progress_[session_id]["error"] = error.what();
            throw;
        }
    }
    return "queued";
}

std::string ProjectRuntimeManager::cancel_workflow(const std::string &session_id) {
    std::lock_guard lock(mutex_);
    if (projects_.find(session_id) == projects_.end()) throw std::invalid_argument("project session not found");
    const auto cancellation = workflow_cancellations_.find(session_id);
    if (cancellation == workflow_cancellations_.end()) throw std::invalid_argument("workflow is not running");
    WorkflowExecutionManager(*projects_.at(session_id)).cancel();
    cancellation->second->store(true);
    if (const auto worker = active_workers_.find(session_id); worker != active_workers_.end())
        worker->second->cancel();
    workflow_states_[session_id] = "cancelling";
    return "cancelling";
}

std::string ProjectRuntimeManager::cancel_operation(const std::string &session_id,
                                                     const std::string &operation_instance) {
    std::lock_guard lock(mutex_);
    if (projects_.find(session_id) == projects_.end())
        throw std::invalid_argument("project session not found");
    const auto run = operation_runs_.find(session_id);
    if (run == operation_runs_.end() ||
        run->second.value("operation_instance", std::string{}) != operation_instance)
        throw std::invalid_argument("operation instance is not the active service run");
    const auto cancellation = operation_cancellations_.find(session_id);
    if (cancellation == operation_cancellations_.end())
        throw std::invalid_argument("operation is not running");
    cancellation->second->store(true);
    run->second["state"] = "cancelling";
    run->second["updated_at_ms"] = detail::unix_time_milliseconds();
    if (const auto worker = active_workers_.find(session_id); worker != active_workers_.end())
        worker->second->cancel();
    return "cancelling";
}

Json ProjectRuntimeManager::run_operation(const std::string &session_id,
                                          const std::string &operation_id,
                                          const Json &parameters,
                                          const std::string &operation_instance,
                                          const Json &inputs,
                                          std::shared_ptr<std::atomic_bool> cancellation, const Json &scope) {
    auto effective_instance = operation_instance.empty() ? operation_id : operation_instance;
    std::string scope_path, node_number;
    Json node_parameters = Json::object();
    Project *project = nullptr;
    const Operation *operation = nullptr;
    Json effective_inputs = inputs;
    if (!cancellation) cancellation = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard lock(mutex_);
        const auto iterator = projects_.find(session_id);
        if (iterator == projects_.end()) throw std::invalid_argument("project session not found");
        operation = operations_->find(operation_id);
        if (!operation) throw std::invalid_argument("operation not found: " + operation_id);
        if (workflow_cancellations_.contains(session_id))
            throw std::invalid_argument("workflow is already running");
        if (const auto running = operation_cancellations_.find(session_id);
            running != operation_cancellations_.end() && running->second != cancellation)
            throw std::invalid_argument("an operation is already running for this project");
        project = iterator->second.get();
        {
            std::lock_guard cache_lock(result_cache_mutex_);
        }
        clear_decoded_trace_cache_locked();
    }

    if (cancellation->load()) throw Error(ErrorCode::Cancelled, "Operation cancelled");

    if (!scope.is_null()) {
        if (!effective_inputs.is_null())
            throw Error(ErrorCode::WorkflowValidation, "Scoped execution cannot also supply explicit inputs");
        effective_inputs = resolve_scoped_operation(session_id, operation_id, effective_instance, scope,
                                                    effective_instance, scope_path, node_number, node_parameters);
    } else if (effective_inputs.is_null())
        effective_inputs = resolve_workflow_inputs(session_id, effective_instance);
    if (!effective_inputs.is_object()) effective_inputs = Json::object();
    if (!scope.is_null()) {
        std::string missing;
        for (const auto &port : operation->definition().input_ports) {
            if (port.optional || effective_inputs.contains(port.id)) continue;
            if (!missing.empty()) missing += ", ";
            missing += port.id;
        }
        if (!missing.empty())
            throw Error(ErrorCode::WorkflowValidation, "Cannot run " + operation_id + " in " + scope_path +
                ": missing published inputs " + missing + ". Run the upstream nodes in the selected scope first.");
    }
    auto effective_parameters = !scope.is_null() && parameters.empty() ? node_parameters : parameters;
    if (!scope.is_null()) {
        for (auto it = effective_inputs.begin(); it != effective_inputs.end();) {
            if (it.key().rfind("parameter:", 0) != 0) { ++it; continue; }
            effective_parameters[it.key().substr(10)] = it.value();
            it = effective_inputs.erase(it);
        }
    }
    const auto resolved_parameters = operation->resolve_parameters(effective_parameters);
    const ResultStore store(project->get_database_path());
    const auto &definition = operation->definition();
    if (definition.operation_role == "variable" && definition.variable_action != "create") {
        const auto name = resolved_parameters.at("name").get<std::string>();
        const auto current = project->read_workflow_variable(definition, name, *operations_);
        const auto &port = definition.output_ports.front();
        auto result_id = current;
        if (definition.variable_action == "set") {
            if (!effective_inputs.contains(port.id) || !effective_inputs.at(port.id).is_object())
                throw Error(ErrorCode::WorkflowValidation, "Variable set requires a published value: " + name);
            result_id = effective_inputs.at(port.id).value("result_id", std::string{});
        }
        const auto inventory = result_inventory(session_id);
        const auto published = std::find_if(inventory.begin(), inventory.end(), [&](const Json &entry) {
            if (entry.value("result_id", std::string{}) != result_id ||
                entry.value("status", std::string{}) != "published") return false;
            const auto revision = entry.find("workflow_revision");
            if (revision == entry.end()) return false;
            try {
                const int version = revision->is_number_integer() ? revision->get<int>() :
                    std::stoi(revision->get<std::string>());
                return project->workflow_result_is_current(entry.value("producer_instance", std::string{}),
                    entry.value("scope_path", std::string{}), version, *operations_);
            } catch (...) { return false; }
        });
        if (published == inventory.end())
            throw Error(ErrorCode::WorkflowValidation, "Variable result is no longer published: " + name);
        const auto descriptor = store.describe_result(result_id);
        Json reference{{"result_id", result_id},
                       {"contract_id", published->value("contract_id", std::string{})},
                       {"representation", published->value("representation", std::string{})}};
        if (reference.value("representation", std::string{}) == "json") {
            reference["format"] = descriptor.value("format", std::string{});
            if (descriptor.value("artifact", Json::object()).value("shape", std::string{}) != "array")
                reference["payload"] = store.read_json_payload(result_id);
        }
        Json emitted = {{port.id, std::move(reference)}};
        const auto binding = project->record_standalone_variable_output(definition, resolved_parameters,
            operation_instance.empty() ? effective_instance : operation_instance, emitted, scope_path);
        return Json{{"status", "completed"}, {"emitted_results", emitted}, {"variable_binding", binding}};
    }
    const auto cache_parameters = detail::stable_cache_value(resolved_parameters, store);
    const auto cache_inputs = detail::stable_cache_value(effective_inputs, store);
    const auto computation_key = operation->definition().cacheable && scope.is_null()
        ? fingerprint::operation(operation_id, effective_instance, operation->definition().version,
                                 cache_parameters, cache_inputs)
        : std::string{};
    const auto cached_results = computation_key.empty() ? Json::array() : store.find_cached_results(computation_key);
    if (cached_results.is_array() && !cached_results.empty()) {
        bool complete = true;
        for (const auto &port : operation->definition().output_ports) {
            // Success signals are run-local notifications, not reusable result
            // payloads. They are emitted again when a cached operation is reused.
            if (port.optional) continue;
            const auto found = std::any_of(cached_results.begin(), cached_results.end(), [&](const Json &result) {
                const auto output_port = detail::json_string_or(result, "output_port_id",
                    detail::json_string_or(result, "contract_id"));
                return output_port == port.id || output_port == port.semantic_contract;
            });
            if (!found) { complete = false; break; }
        }
        if (complete) {
            Json emitted_results = Json::object();
            for (const auto &result : cached_results) {
                const auto output_port = detail::json_string_or(result, "output_port_id",
                    detail::json_string_or(result, "contract_id"));
                Json reference{{"result_id", result.value("result_id", std::string{})},
                               {"payload_ref", result.value("payload_ref", std::string{})},
                               {"contract_id", result.value("contract_id", output_port)},
                               {"representation", result.value("representation", result.value("kind", std::string{}))}};
                if (reference.value("representation", std::string{}) == "json") {
                    const auto id = reference.value("result_id", std::string{});
                    const auto descriptor = store.describe_result(id);
                    reference["format"] = descriptor.value("format", std::string{});
                    if (descriptor.value("artifact", Json::object()).value("shape", std::string{}) != "array")
                        reference["payload"] = store.read_json_payload(id);
                }
                emitted_results[output_port] = std::move(reference);
            }
            if (operation_log_callback_)
                operation_log_callback_(session_id, operation_id,
                                       "operation.cache_reused (" + operation_id + "): Reused service results; operation execution skipped.");
            return Json{{"emitted_results", std::move(emitted_results)}, {"cache_hit", true}};
        }
    }

    if (operation_log_callback_ && !computation_key.empty())
        operation_log_callback_(session_id, operation_id,
            "operation.cache_miss (" + operation_id + "): No complete checksum-validated result set matched computation key " +
            computation_key + ".");

    if (cancellation->load()) throw Error(ErrorCode::Cancelled, "Operation cancelled");

    {
        std::lock_guard lock(mutex_);
        if (workflow_cancellations_.contains(session_id))
            throw std::invalid_argument("workflow is already running");
        if (const auto running = operation_cancellations_.find(session_id);
            running != operation_cancellations_.end() && running->second != cancellation)
            throw std::invalid_argument("an operation is already running for this project");
        operation_cancellations_[session_id] = cancellation;
    }

    const auto worker_run_id = detail::create_operation_run_id();
    WorkerRequest request;
    request.executable = configuration_path_.parent_path() /
#ifdef _WIN32
        "streamfind-worker.exe";
#else
        "streamfind-worker";
#endif
    request.configuration = configuration_path_;
    request.memory_limit_mb = detail::configured_worker_memory_limit_mb(configuration_path_);
    request.service_port = service_port_;
    request.session_id = session_id;
    request.run_id = worker_run_id;
    request.operation_id = operation_id;
    request.operation_instance = effective_instance;
    request.operation = operations_->find(operation_id)->definition().id;
    request.project_database_path = project->get_database_path();
    request.computation_key = computation_key;
    request.workflow = project->get_workflow().to_json();
    request.parameters = resolved_parameters;
    request.inputs = effective_inputs;
    if (!scope_path.empty()) {
        request.inputs["$streamfind_scope_path"] = scope_path;
        request.inputs["$streamfind_node_number"] = node_number;
    }
    {
        std::lock_guard lock(mutex_);
        request.plugin_generation = plugin_snapshot_.value("generation", static_cast<std::uint64_t>(0));
        request.plugin_versions = plugin_snapshot_.value("plugins", Json::array());
    }
    auto worker = std::make_shared<WorkerProcess>(std::move(request),
        [this, session_id](const WorkerMetadata &metadata, std::string_view type,
                           std::string_view message, const Json &payload) {
            if (type == "worker.started") {
                if (operation_event_callback_) operation_event_callback_(session_id, metadata.operation_id, "worker.started", metadata.to_json());
            } else if (type == "operation.log") {
                if (operation_log_callback_) operation_log_callback_(session_id, payload.value("operation_id", ""), message);
            } else if (type != "worker.started" && operation_event_callback_ &&
                       type != "operation.started" && type != "operation.completed" &&
                       type != "operation.failed") {
                operation_event_callback_(session_id, payload.value("operation_id", ""), type, payload);
            }
        });
    {
        std::lock_guard lock(mutex_);
        active_workers_[session_id] = worker;
        active_worker_run_ids_[session_id] = worker_run_id;
    }
    try {
        WorkerResult worker_result;
        try {
            worker_result = worker->run();
        } catch (const std::exception &error) {
            abort_worker_output_leases(session_id, worker_run_id);
            const auto cleanup_error = detail::discard_failed_worker_results(
                project->get_database_path(), worker_run_id);
            std::lock_guard lock(mutex_);
            operation_cancellations_.erase(session_id);
            active_workers_.erase(session_id);
            active_worker_run_ids_.erase(session_id);
            if (!cleanup_error.empty())
                throw std::runtime_error(detail::append_cleanup_diagnostic(error.what(), cleanup_error));
            throw;
        } catch (...) {
            abort_worker_output_leases(session_id, worker_run_id);
            const auto cleanup_error = detail::discard_failed_worker_results(
                project->get_database_path(), worker_run_id);
            std::lock_guard lock(mutex_);
            operation_cancellations_.erase(session_id);
            active_workers_.erase(session_id);
            active_worker_run_ids_.erase(session_id);
            if (!cleanup_error.empty())
                throw std::runtime_error(detail::append_cleanup_diagnostic(
                    "unknown worker execution failure", cleanup_error));
            throw;
        }
        abort_worker_output_leases(session_id, worker_run_id);
        if (operation_event_callback_) {
            const auto worker_event = worker_result.cancelled
                ? "worker.cancelled"
                : worker_result.error.empty() && worker_result.exit_code == 0
                    ? "worker.completed"
                    : "worker.failed";
            operation_event_callback_(session_id, worker_result.worker.operation_id,
                                      worker_event, worker_result.worker.to_json());
        }
        if (worker_result.cancelled) {
            const auto cleanup_error = detail::discard_failed_worker_results(
                project->get_database_path(), worker_run_id);
            throw Error(ErrorCode::Cancelled, detail::append_cleanup_diagnostic(
                "Operation cancelled", cleanup_error));
        }
        if (!worker_result.error.empty()) {
            const auto cleanup_error = detail::discard_failed_worker_results(
                project->get_database_path(), worker_run_id);
            throw Error(ErrorCode::MethodExecution, detail::append_cleanup_diagnostic(
                worker_result.error, cleanup_error));
        }
        const auto emitted = worker_result.result.value("emitted_results", Json::object());
        if (emitted.is_object()) {
            std::vector<Json> manifests;
            for (const auto &[output_port, reference] : emitted.items()) {
                static_cast<void>(output_port);
                if (!reference.is_object()) continue;
                const auto result_id = reference.value("result_id", std::string{});
                if (result_id.empty()) continue;
                manifests.push_back(store.describe_result_metadata(result_id));
            }
            try {
                project->register_result_manifests(manifests);
            } catch (...) {
                const auto cleanup_error = detail::discard_failed_worker_results(
                    project->get_database_path(), worker_run_id);
                if (!cleanup_error.empty())
                    throw std::runtime_error(detail::append_cleanup_diagnostic(
                        "Could not register all operation outputs", cleanup_error));
                throw;
            }
        }
        {
            std::lock_guard lock(mutex_);
            operation_cancellations_.erase(session_id);
            active_workers_.erase(session_id);
            active_worker_run_ids_.erase(session_id);
        }
        if (definition.operation_role == "variable" && definition.variable_action == "create") {
            const auto binding = project->record_standalone_variable_output(
                definition, resolved_parameters, operation_instance.empty() ? effective_instance : operation_instance,
                worker_result.result.at("emitted_results"), scope_path);
            worker_result.result["variable_binding"] = binding;
        }
        return worker_result.result;
    } catch (...) {
        std::lock_guard lock(mutex_);
        operation_cancellations_.erase(session_id);
        active_workers_.erase(session_id);
        active_worker_run_ids_.erase(session_id);
        throw;
    }
}

std::vector<ProjectSessionDto> ProjectRuntimeManager::list() const {
    struct ProjectSnapshot {
        std::string session_id;
        std::shared_ptr<Project> project;
        std::shared_ptr<void> folder_lock;
    };
    std::vector<ProjectSnapshot> snapshots;
    {
        std::lock_guard lock(mutex_);
        snapshots.reserve(projects_.size());
        for (const auto &[session_id, project] : projects_) {
            const auto folder_lock = project_folder_locks_.find(session_id);
            snapshots.push_back(ProjectSnapshot{
                session_id, project,
                folder_lock == project_folder_locks_.end() ? std::shared_ptr<void>{} : folder_lock->second});
        }
    }
    std::vector<ProjectSessionDto> result;
    result.reserve(snapshots.size());
    for (const auto &snapshot : snapshots) {
        result.push_back(describe(snapshot.session_id, *snapshot.project));
        static_cast<void>(snapshot.folder_lock);
    }
    return result;
}

bool ProjectRuntimeManager::contains(const std::string &session_id) const {
    std::lock_guard lock(mutex_);
    return projects_.contains(session_id);
}

void ProjectRuntimeManager::set_operation_log_callback(
    std::function<void(const std::string &, std::string_view, std::string_view)> callback) {
    std::lock_guard lock(mutex_);
    operation_log_callback_ = std::move(callback);
}

void ProjectRuntimeManager::set_operation_event_callback(
    std::function<void(const std::string &, std::string_view, std::string_view, const Json &)> callback) {
    std::lock_guard lock(mutex_);
    operation_event_callback_ = std::move(callback);
}

void ProjectRuntimeManager::set_plugin_snapshot(const Json &snapshot) {
    std::lock_guard lock(mutex_);
    plugin_snapshot_ = snapshot;
}

}  // namespace streamfind::service
