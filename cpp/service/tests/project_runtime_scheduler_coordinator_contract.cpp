#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

#include "streamfind/project.hpp"
#include "streamfind/service/project_runtime_manager.hpp"
#include "streamfind/service/result_store.hpp"

namespace streamfind::service::scheduler_coordinator_test {

using namespace std::chrono_literals;

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = 8000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return predicate();
}

void close_after_worker_finishes(streamfind::service::ProjectRuntimeManager &manager,
                                 const std::string &session_id) {
    const auto closed = wait_until([&] {
        try {
            static_cast<void>(manager.close(session_id));
            return true;
        } catch (const std::invalid_argument &error) {
            const std::string message = error.what();
            if (message == "workflow is already running" ||
                message == "cannot close a project while an operation is running")
                return false;
            throw;
        }
    });
    require(closed, "workflow worker did not finish cleanup before the project close deadline");
}

streamfind::OperationDefinition make_fixture_operation(const std::string &id,
                                                       const std::string &name) {
    streamfind::OperationDefinition definition;
    definition.id = id;
    definition.name = name;
    definition.plugin = "test";
    definition.parameters = streamfind::ParameterSchema::from_json(streamfind::Json::array({
        streamfind::Json{{"name", "mode"}, {"type", streamfind::Json{{"type", "string"}}}, {"default", "block"}},
        streamfind::Json{{"name", "failure_marker_path"},
            {"type", streamfind::Json{{"type", "string"}}}, {"default", ""}}
    }));
    return definition;
}

streamfind::OperationRegistry make_operations() {
    streamfind::OperationRegistry operations;
    operations.register_operation(streamfind::Operation(make_fixture_operation(
        "test.scheduler_fixture_worker", "Scheduler coordinator fixture worker")));
    operations.register_operation(streamfind::Operation(make_fixture_operation(
        "test.scheduler_fixture_worker_secondary", "Scheduler coordinator secondary fixture worker")));
    return operations;
}

streamfind::Json interval_configuration(streamfind::Json configuration, int seconds = 1) {
    configuration["scheduler"] = streamfind::Json{
        {"enabled", true}, {"execution_mode", "detailed"},
        {"trigger", streamfind::Json{{"type", "interval"}, {"seconds", seconds}}}};
    return configuration;
}

streamfind::Json after_completion_configuration(streamfind::Json configuration,
                                               int max_retries = 0,
                                               int retry_delay_seconds = 1) {
    streamfind::Json scheduler{{"enabled", true}, {"execution_mode", "detailed"},
        {"trigger", streamfind::Json{{"type", "after_completion"}, {"delay_seconds", 0}}}};
    if (max_retries > 0)
        scheduler["retry_policy"] = streamfind::Json{{"max_retries", max_retries},
            {"retry_delay_seconds", retry_delay_seconds}};
    configuration["scheduler"] = std::move(scheduler);
    return configuration;
}

void save_worker_workflow(streamfind::service::ProjectRuntimeManager &manager,
                          const std::string &session_id, const std::string &mode,
                          const std::filesystem::path &failure_marker = {}) {
    auto parameters = streamfind::Json{{"mode", mode}};
    if (!failure_marker.empty())
        parameters["failure_marker_path"] = failure_marker.string();
    auto workflow = manager.workflow_definition(session_id).at("workflow");
    workflow["operations"] = streamfind::Json::array({streamfind::Json{
        {"id", 1}, {"operation", "test.scheduler_fixture_worker"},
        {"parameters", std::move(parameters)}, {"inputs", streamfind::Json::object()}}});
    workflow["connections"] = streamfind::Json::array();
    static_cast<void>(manager.save_workflow(session_id, workflow));
}

void save_two_operation_workflow(streamfind::service::ProjectRuntimeManager &manager,
                                 const std::string &session_id) {
    auto workflow = manager.workflow_definition(session_id).at("workflow");
    workflow["operations"] = streamfind::Json::array({
        streamfind::Json{{"id", 1}, {"operation", "test.scheduler_fixture_worker"},
            {"parameters", streamfind::Json{{"mode", "success"}}},
            {"inputs", streamfind::Json::object()}},
        streamfind::Json{{"id", 2}, {"operation", "test.scheduler_fixture_worker_secondary"},
            {"parameters", streamfind::Json{{"mode", "success"}}},
            {"inputs", streamfind::Json::object()}}
    });
    workflow["connections"] = streamfind::Json::array();
    static_cast<void>(manager.save_workflow(session_id, workflow));
}

void verify_manual_multi_operation_run_with_scheduler_off(const std::filesystem::path &path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18801);
    manager.create("manual-multi-operation-session", {path, {}});
    const auto initial_configuration = manager.project_configuration("manual-multi-operation-session");
    bool stale_configuration_conflict = false;
    try {
        manager.set_project_configuration("manual-multi-operation-session", initial_configuration,
            initial_configuration.value("configuration_revision", std::int64_t{1}) - 1);
    } catch (const streamfind::service::ProjectConfigurationRevisionConflict &conflict) {
        stale_configuration_conflict = conflict.expected() == 0 && conflict.current() == 1;
    }
    require(stale_configuration_conflict,
        "stale project configuration revisions did not produce a typed conflict");
    save_two_operation_workflow(manager, "manual-multi-operation-session");
    require(!manager.project_configuration("manual-multi-operation-session")
                .at("scheduler").value("enabled", true),
        "new manual-run fixture unexpectedly has its scheduler enabled");

    require(manager.start_workflow("manual-multi-operation-session", "detailed") == "queued",
        "manual multi-operation workflow did not enter the common queued execution path");
    const auto completed = wait_until([&] {
        const auto snapshot = manager.workflow_snapshot("manual-multi-operation-session");
        return snapshot.value("state", std::string{}) == "completed" &&
            snapshot.value("progress", streamfind::Json::object()).value("completed", 0) == 2;
    });
    require(completed, "manual two-operation workflow did not complete both operations");
    std::this_thread::sleep_for(1200ms);
    const auto state = manager.scheduler_state("manual-multi-operation-session");
    const auto scheduler_state = state.at("scheduler");
    require((scheduler_state.is_null() ||
                scheduler_state.value("lifecycle", std::string{}) == "disabled") &&
            state.at("occurrences").empty() && state.at("run_history").size() == 1 &&
            state.at("run_history").front().value("trigger_kind", std::string{}) == "manual" &&
            state.at("run_history").front().value("outcome", std::string{}) == "completed",
        "manual run while scheduling was Off created recurrence or an incorrect run-history outcome");

    save_worker_workflow(manager, "manual-multi-operation-session", "crash");
    require(manager.start_workflow("manual-multi-operation-session", "detailed") == "queued",
        "manual failing workflow did not enter the common queued execution path");
    const auto failed = wait_until([&] {
        return manager.workflow_snapshot("manual-multi-operation-session")
            .value("state", std::string{}) == "failed";
    });
    require(failed, "manual failing workflow did not reach a failed terminal state");
    const auto outcomes = manager.scheduler_state("manual-multi-operation-session");
    require(outcomes.at("occurrences").empty() && outcomes.at("run_history").size() == 2 &&
            outcomes.at("run_history").at(0).value("trigger_kind", std::string{}) == "manual" &&
            outcomes.at("run_history").at(0).value("outcome", std::string{}) == "failed" &&
            outcomes.at("run_history").at(1).value("outcome", std::string{}) == "completed",
        "manual failure while scheduling was Off created recurrence or incorrect terminal history");
    close_after_worker_finishes(manager, "manual-multi-operation-session");
}

void verify_unloaded_project_is_not_scheduled(const std::filesystem::path &path) {
    {
        auto project = streamfind::Project::create({path, streamfind::Json::object()});
        const auto configuration = project.get_configuration();
        project.set_configuration(interval_configuration(configuration),
            configuration.value("configuration_revision", std::int64_t{1}));
    }

    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18792);
    std::this_thread::sleep_for(1300ms);
    auto unopened = streamfind::Project::open({path, streamfind::Json::object()});
    const auto state = unopened.get_scheduler_state();
    require(state.at("occurrences").empty() && state.at("run_history").empty(),
        "service scheduler ran a project that was not open in its runtime manager");
}

void verify_standalone_operation_retains_due_run(const std::filesystem::path &path) {
    auto operations = make_operations();
    std::mutex clock_mutex;
    std::string now = "2025-02-01 00:00:00";
    streamfind::service::ProjectRuntimeManager::SchedulerHooks hooks;
    hooks.utc_now = [&] {
        std::lock_guard lock(clock_mutex);
        return now;
    };
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18793,
        std::move(hooks));
    manager.create("scheduler-busy-session", {path, {}});
    save_worker_workflow(manager, "scheduler-busy-session", "success");
    static_cast<void>(manager.start_operation("scheduler-busy-session", "test.scheduler_fixture_worker",
        streamfind::Json{{"mode", "block"}}, "blocking-operation", streamfind::Json::object()));

    const auto operation_running = wait_until([&] {
        return manager.operation_snapshot("scheduler-busy-session", "blocking-operation")
            .value("state", std::string{}) == "running";
    });
    require(operation_running, "standalone operation worker did not reach the running state");

    const auto configuration = manager.project_configuration("scheduler-busy-session");
    manager.set_project_configuration("scheduler-busy-session", interval_configuration(configuration, 4),
        configuration.value("configuration_revision", std::int64_t{1}));
    const auto seeded = wait_until([&] {
        const auto scheduler = manager.scheduler_state("scheduler-busy-session").at("scheduler");
        return scheduler.is_object() && scheduler.value("next_due", std::string{}).size() >= 19;
    });
    require(seeded, "coordinator did not seed the busy-project interval deadline");
    const auto next_due = manager.scheduler_state("scheduler-busy-session")
        .at("scheduler").at("next_due").get<std::string>();
    {
        std::lock_guard lock(clock_mutex);
        now = next_due;
    }

    const auto occurrence_retained = wait_until([&] {
        const auto occurrences = manager.scheduler_state("scheduler-busy-session").at("occurrences");
        if (occurrences.empty()) return false;
        const auto status = occurrences.back().value("status", std::string{});
        return status == "pending" || status == "due";
    }, 9000ms);
    require(occurrence_retained,
        "scheduled occurrence was not retained while a standalone operation owned the project");
    require(manager.scheduler_state("scheduler-busy-session").at("run_history").empty(),
        "scheduler admitted a workflow while the standalone operation was running");

    static_cast<void>(manager.cancel_operation("scheduler-busy-session", "blocking-operation"));
    const auto scheduled_run_started = wait_until([&] {
        return !manager.scheduler_state("scheduler-busy-session").at("run_history").empty();
    }, 6000ms);
    require(scheduled_run_started,
        "retained scheduled occurrence was not admitted after the standalone operation finished");
    const auto scheduled_run_finished = wait_until([&] {
        const auto state = manager.workflow_snapshot("scheduler-busy-session").value("state", std::string{});
        return state == "completed" || state == "failed" || state == "cancelled";
    });
    require(scheduled_run_finished &&
            manager.workflow_snapshot("scheduler-busy-session").value("state", std::string{}) == "completed",
        "admitted one-operation scheduled workflow did not complete successfully");
    close_after_worker_finishes(manager, "scheduler-busy-session");
}

void verify_interval_waits_for_long_scheduled_workflow(const std::filesystem::path &path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18798);
    manager.create("scheduler-long-run-session", {path, {}});
    save_worker_workflow(manager, "scheduler-long-run-session", "slow");
    const auto configuration = manager.project_configuration("scheduler-long-run-session");
    manager.set_project_configuration("scheduler-long-run-session",
        interval_configuration(configuration, 1),
        configuration.value("configuration_revision", std::int64_t{1}));

    const auto first_run_started = wait_until([&] {
        const auto history = manager.scheduler_state("scheduler-long-run-session").at("run_history");
        return !history.empty() && history.front().value("trigger_kind", std::string{}) == "interval" &&
            history.front().value("outcome", std::string{}) == "running";
    });
    require(first_run_started, "first scheduled workflow did not start");
    const auto first_launch_id = manager.scheduler_state("scheduler-long-run-session")
        .at("run_history").front().at("launch_id").get<std::string>();

    std::this_thread::sleep_for(1500ms);
    const auto while_busy = manager.scheduler_state("scheduler-long-run-session");
    require(while_busy.at("run_history").size() == 1 &&
            while_busy.at("run_history").front().value("launch_id", std::string{}) == first_launch_id &&
            while_busy.at("run_history").front().value("outcome", std::string{}) == "running",
        "interval scheduler admitted another workflow while the scheduled workflow was still running");

    const auto second_run_started = wait_until([&] {
        const auto history = manager.scheduler_state("scheduler-long-run-session").at("run_history");
        return history.size() >= 2 && history.front().value("trigger_kind", std::string{}) == "interval" &&
            history.front().value("launch_id", std::string{}) != first_launch_id &&
            history.front().value("outcome", std::string{}) == "running";
    }, 8000ms);
    require(second_run_started,
        "interval scheduler did not admit the coalesced due run after the long workflow completed");

    auto history = manager.scheduler_state("scheduler-long-run-session").at("run_history");
    const auto first_run = std::find_if(history.begin(), history.end(), [&](const auto &run) {
        return run.value("launch_id", std::string{}) == first_launch_id;
    });
    require(first_run != history.end() && first_run->value("outcome", std::string{}) == "completed" &&
            history.front().value("started_at", std::string{}) >= first_run->value("finished_at", std::string{}),
        "coalesced scheduled run did not wait for completion of the active workflow");

    auto disabled = manager.project_configuration("scheduler-long-run-session");
    disabled["scheduler"]["enabled"] = false;
    manager.set_project_configuration("scheduler-long-run-session", disabled,
        disabled.value("configuration_revision", std::int64_t{1}));
    const auto second_run_finished = wait_until([&] {
        const auto snapshot = manager.workflow_snapshot("scheduler-long-run-session");
        return snapshot.value("state", std::string{}) == "completed";
    });
    require(second_run_finished, "second scheduled workflow did not finish after scheduling was disabled");
    close_after_worker_finishes(manager, "scheduler-long-run-session");
}

void verify_multiple_loaded_projects_run_when_due(const std::filesystem::path &first_path,
                                                  const std::filesystem::path &second_path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18802);
    manager.create("scheduler-due-project-a", {first_path, {}});
    manager.create("scheduler-due-project-b", {second_path, {}});
    save_worker_workflow(manager, "scheduler-due-project-a", "slow");
    save_worker_workflow(manager, "scheduler-due-project-b", "slow");
    const auto first_configuration = manager.project_configuration("scheduler-due-project-a");
    manager.set_project_configuration("scheduler-due-project-a",
        interval_configuration(first_configuration, 1),
        first_configuration.value("configuration_revision", std::int64_t{1}));
    const auto second_configuration = manager.project_configuration("scheduler-due-project-b");
    manager.set_project_configuration("scheduler-due-project-b",
        interval_configuration(second_configuration, 1),
        second_configuration.value("configuration_revision", std::int64_t{1}));

    const auto both_started = wait_until([&] {
        const auto first_history = manager.scheduler_state("scheduler-due-project-a").at("run_history");
        const auto second_history = manager.scheduler_state("scheduler-due-project-b").at("run_history");
        return !first_history.empty() && !second_history.empty() &&
            first_history.front().value("outcome", std::string{}) == "running" &&
            second_history.front().value("outcome", std::string{}) == "running";
    });
    require(both_started, "coincident due schedules did not start workflows for both loaded projects");

    for (const auto &session_id : {"scheduler-due-project-a", "scheduler-due-project-b"}) {
        auto configuration = manager.project_configuration(session_id);
        configuration["scheduler"]["enabled"] = false;
        manager.set_project_configuration(session_id, configuration,
            configuration.value("configuration_revision", std::int64_t{1}));
    }
    const auto both_completed = wait_until([&] {
        return manager.workflow_snapshot("scheduler-due-project-a").value("state", std::string{}) == "completed" &&
            manager.workflow_snapshot("scheduler-due-project-b").value("state", std::string{}) == "completed";
    }, 8000ms);
    require(both_completed, "one of the coincident project workflows did not complete");
    const auto first_history = manager.scheduler_state("scheduler-due-project-a").at("run_history");
    const auto second_history = manager.scheduler_state("scheduler-due-project-b").at("run_history");
    require(first_history.size() == 1 && second_history.size() == 1 &&
            first_history.front().value("outcome", std::string{}) == "completed" &&
            second_history.front().value("outcome", std::string{}) == "completed" &&
            first_history.front().value("launch_id", std::string{}) !=
                second_history.front().value("launch_id", std::string{}),
        "coincident project schedules did not retain independent completed launch histories");
    close_after_worker_finishes(manager, "scheduler-due-project-a");
    close_after_worker_finishes(manager, "scheduler-due-project-b");
}

void verify_injected_clock_dispatches_due_work(const std::filesystem::path &path) {
    auto operations = make_operations();
    std::mutex clock_mutex;
    std::condition_variable launch_condition;
    std::string now = "2025-02-01 00:00:00";
    std::string launched_session;
    streamfind::Json launched_occurrence;
    streamfind::service::ProjectRuntimeManager::SchedulerHooks hooks;
    hooks.utc_now = [&] {
        std::lock_guard lock(clock_mutex);
        return now;
    };
    hooks.launch = [&](const std::string &session_id, const streamfind::Json &occurrence) {
        std::lock_guard lock(clock_mutex);
        launched_session = session_id;
        launched_occurrence = occurrence;
        launch_condition.notify_all();
    };
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18794,
        std::move(hooks));
    manager.create("scheduler-clock-session", {path, {}});
    const auto configuration = manager.project_configuration("scheduler-clock-session");
    manager.set_project_configuration("scheduler-clock-session", interval_configuration(configuration),
        configuration.value("configuration_revision", std::int64_t{1}));

    const auto seeded = wait_until([&] {
        const auto scheduler = manager.scheduler_state("scheduler-clock-session").at("scheduler");
        return scheduler.is_object() && scheduler.value("next_due", std::string{}).size() >= 19;
    });
    require(seeded, "coordinator did not seed its first interval deadline");
    const auto next_due = manager.scheduler_state("scheduler-clock-session")
        .at("scheduler").at("next_due").get<std::string>();
    {
        std::lock_guard lock(clock_mutex);
        now = next_due;
    }

    std::unique_lock lock(clock_mutex);
    const bool dispatched = launch_condition.wait_for(lock, 4s, [&] { return !launched_session.empty(); });
    require(dispatched, "injected coordinator clock did not dispatch the due occurrence");
    require(launched_session == "scheduler-clock-session" &&
            launched_occurrence.value("trigger_kind", std::string{}) == "interval" &&
            launched_occurrence.value("attempt", 0) == 1,
        "fake launcher received an unexpected project or schedule occurrence");
    lock.unlock();
    manager.close("scheduler-clock-session");
}

void verify_live_coordinator_coalesces_interval_drift(const std::filesystem::path &path) {
    auto operations = make_operations();
    std::mutex clock_mutex;
    std::condition_variable launch_condition;
    std::string now = "2025-02-01 00:00:00";
    streamfind::Json first_occurrence;
    streamfind::service::ProjectRuntimeManager::SchedulerHooks hooks;
    hooks.utc_now = [&] {
        std::lock_guard lock(clock_mutex);
        return now;
    };
    hooks.launch = [&](const std::string &, const streamfind::Json &occurrence) {
        std::lock_guard lock(clock_mutex);
        if (first_occurrence.is_null()) first_occurrence = occurrence;
        launch_condition.notify_all();
    };
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18797,
        std::move(hooks));
    manager.create("scheduler-drift-session", {path, {}});
    const auto configuration = manager.project_configuration("scheduler-drift-session");
    manager.set_project_configuration("scheduler-drift-session",
        interval_configuration(configuration, 2),
        configuration.value("configuration_revision", std::int64_t{1}));

    const auto seeded = wait_until([&] {
        const auto scheduler = manager.scheduler_state("scheduler-drift-session").at("scheduler");
        return scheduler.is_object() && scheduler.value("next_due", std::string{}).size() >= 19;
    });
    require(seeded, "coordinator did not seed the interval deadline before simulated drift");
    {
        std::lock_guard lock(clock_mutex);
        now = "2025-02-01 00:00:10";
    }

    std::unique_lock lock(clock_mutex);
    const bool dispatched = launch_condition.wait_for(lock, 4s, [&] { return !first_occurrence.is_null(); });
    require(dispatched, "coordinator did not dispatch after several interval slots elapsed");
    const auto dispatched_occurrence = first_occurrence;
    lock.unlock();
    const auto state = manager.scheduler_state("scheduler-drift-session");
    const auto next_due = state.at("scheduler").at("next_due").get<std::string>();
    require(next_due > "2025-02-01 00:00:10" && state.at("occurrences").size() == 1 &&
            state.at("occurrences").front().value("status", std::string{}) == "due" &&
            dispatched_occurrence.value("trigger_kind", std::string{}) == "interval",
        "live coordinator did not coalesce missed interval slots to one due occurrence and a future deadline");
    manager.close("scheduler-drift-session");
}

void verify_scheduled_cancellation_suspends(const std::filesystem::path &path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18795);
    manager.create("scheduler-cancel-session", {path, {}});
    save_worker_workflow(manager, "scheduler-cancel-session", "block");
    const auto configuration = manager.project_configuration("scheduler-cancel-session");
    manager.set_project_configuration("scheduler-cancel-session",
        after_completion_configuration(configuration),
        configuration.value("configuration_revision", std::int64_t{1}));

    const auto running = wait_until([&] {
        return manager.workflow_snapshot("scheduler-cancel-session").value("state", std::string{}) == "running";
    });
    require(running, "after-completion scheduler did not start its workflow");
    static_cast<void>(manager.cancel_workflow("scheduler-cancel-session"));
    const auto cancelled = wait_until([&] {
        return manager.workflow_snapshot("scheduler-cancel-session").value("state", std::string{}) == "cancelled";
    });
    require(cancelled, "scheduled workflow did not reach cancelled state");
    const auto state = manager.scheduler_state("scheduler-cancel-session");
    require(state.at("scheduler").value("lifecycle", std::string{}) == "suspended" &&
            state.at("run_history").size() == 1 &&
            state.at("run_history").front().value("outcome", std::string{}) == "cancelled",
        "cancelling a scheduled workflow did not suspend recurrence and persist its outcome");
    close_after_worker_finishes(manager, "scheduler-cancel-session");
}

void verify_bounded_scheduled_retry(const std::filesystem::path &path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18796);
    manager.create("scheduler-retry-session", {path, {}});
    save_worker_workflow(manager, "scheduler-retry-session", "crash");
    const auto configuration = manager.project_configuration("scheduler-retry-session");
    manager.set_project_configuration("scheduler-retry-session",
        after_completion_configuration(configuration, 1, 1),
        configuration.value("configuration_revision", std::int64_t{1}));

    std::set<std::string> observed_launches;
    const auto final_attempt_finished = wait_until([&] {
        const auto workflow = manager.workflow_snapshot("scheduler-retry-session");
        const auto launch_id = workflow.value("progress", streamfind::Json::object())
            .value("launch_id", std::string{});
        if (!launch_id.empty()) observed_launches.insert(launch_id);
        const auto state = workflow.value("state", std::string{});
        return observed_launches.size() >= 2 &&
            (state == "completed" || state == "failed" || state == "cancelled");
    }, 12000ms);
    require(final_attempt_finished,
        "scheduler did not finish the configured retry attempt within the deadline");
    const auto state = manager.scheduler_state("scheduler-retry-session");
    require(state.at("run_history").size() == 2 &&
            state.at("run_history").at(0).value("attempt", std::string{}) == "2" &&
            state.at("run_history").at(1).value("attempt", std::string{}) == "1" &&
            state.at("occurrences").size() == 1 &&
            state.at("occurrences").front().value("status", std::string{}) == "failed",
        "scheduled execution retry count or terminal occurrence status was incorrect");
    close_after_worker_finishes(manager, "scheduler-retry-session");
}

void verify_scheduled_retry_can_complete(const std::filesystem::path &path) {
    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18799);
    manager.create("scheduler-retry-success-session", {path, {}});
    save_worker_workflow(manager, "scheduler-retry-success-session", "fail-once",
        path.parent_path() / ".scheduler-fixture-failed-once");
    const auto configuration = manager.project_configuration("scheduler-retry-success-session");
    manager.set_project_configuration("scheduler-retry-success-session",
        after_completion_configuration(configuration, 1, 1),
        configuration.value("configuration_revision", std::int64_t{1}));

    const auto retry_completed = wait_until([&] {
        const auto state = manager.scheduler_state("scheduler-retry-success-session");
        const auto &history = state.at("run_history");
        return history.size() >= 2 &&
            history.at(0).value("outcome", std::string{}) == "completed" &&
            history.at(1).value("outcome", std::string{}) == "failed";
    }, 12000ms);
    if (!retry_completed)
        throw std::runtime_error("scheduler retry after a transient operation failure did not complete successfully: " +
            manager.scheduler_state("scheduler-retry-success-session").dump());

    auto updated = manager.project_configuration("scheduler-retry-success-session");
    updated["scheduler"]["enabled"] = false;
    manager.set_project_configuration("scheduler-retry-success-session", updated,
        updated.value("configuration_revision", std::int64_t{1}));
    const auto state = manager.scheduler_state("scheduler-retry-success-session");
    require(state.at("occurrences").size() == 1 &&
            state.at("occurrences").front().value("status", std::string{}) == "completed" &&
            state.at("run_history").size() == 2 &&
            state.at("run_history").at(0).value("attempt", std::string{}) == "2" &&
            state.at("run_history").at(1).value("attempt", std::string{}) == "1",
        "successful retry did not complete its original occurrence with ordered attempt history");
    close_after_worker_finishes(manager, "scheduler-retry-success-session");
}

void verify_interrupted_scheduled_run_is_suspended_on_reopen(const std::filesystem::path &path) {
    std::filesystem::create_directories(path.parent_path());
    streamfind::service::ResultStore result_store(path);
    const auto store = result_store.initialize(false);
    streamfind::ProjectOptions options{path, streamfind::Json::object(), store.store_id};
    auto project = streamfind::Project::create(options);
    auto configuration = after_completion_configuration(project.get_configuration());
    project.set_configuration(configuration,
        configuration.value("configuration_revision", std::int64_t{1}));
    const auto due = project.collect_due_schedule_occurrences();
    require(due.size() == 1, "recovery fixture did not produce one due schedule occurrence");
    const auto workflow = project.get_workflow().to_json();
    const auto launch_id = std::string("simulated-service-crash-launch");
    streamfind::WorkflowExecutionManager execution(project);
    execution.create({
        {"workflow_revision", workflow.at("metadata").value("version", 1)},
        {"definition_revision", workflow.at("metadata").value("definition_revision", 1)},
        {"workflow_id", due.front().at("workflow_id")},
        {"execution_mode", due.front().at("execution_mode")},
        {"trigger_kind", due.front().at("trigger_kind")},
        {"launch_id", launch_id},
        {"progress", streamfind::Json{{"launch_id", launch_id}}},
        {"schedule_id", due.front().at("schedule_id")},
        {"schedule_generation", due.front().at("schedule_generation")},
        {"occurrence_key", due.front().at("occurrence_key")},
        {"attempt", due.front().at("attempt")}});
    require(execution.current().value("status", std::string{}) == "queued",
        "recovery fixture did not persist the admitted execution before worker startup");
    project.close();

    auto reopened = streamfind::Project::open(options);
    const auto recovered = reopened.get_scheduler_state();
    require(streamfind::WorkflowExecutionManager(reopened).current().value("status", std::string{}) == "interrupted" &&
            recovered.at("scheduler").value("lifecycle", std::string{}) == "suspended" &&
            recovered.at("occurrences").size() == 1 &&
            recovered.at("occurrences").front().value("status", std::string{}) == "interrupted" &&
            recovered.at("run_history").size() == 1 &&
            recovered.at("run_history").front().value("outcome", std::string{}) == "interrupted",
        "project reopen did not reconcile the interrupted scheduled launch and suspend recurrence");
    require(reopened.collect_due_schedule_occurrences().empty(),
        "interrupted scheduled work was re-admitted immediately after project recovery");
    reopened.close();

    auto operations = make_operations();
    streamfind::service::ProjectRuntimeManager manager(operations,
        std::filesystem::path(STREAMFIND_RETRY_WORKER_DIR) / "streamfind.json", 18800);
    manager.open("recovered-scheduler-session", {path, {}});
    std::this_thread::sleep_for(1300ms);
    const auto after_coordinator_tick = manager.scheduler_state("recovered-scheduler-session");
    require(after_coordinator_tick.at("scheduler").value("lifecycle", std::string{}) == "suspended" &&
            after_coordinator_tick.at("occurrences").size() == 1 &&
            after_coordinator_tick.at("run_history").size() == 1,
        "service coordinator replayed an interrupted scheduled launch after reopening the project");
    static_cast<void>(manager.close("recovered-scheduler-session"));
}

}  // namespace streamfind::service::scheduler_coordinator_test

int main() {
    using namespace streamfind::service::scheduler_coordinator_test;
    const auto run_id = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::path(STREAMFIND_TEST_PROJECTS_DIR) /
        ("project-runtime-scheduler-coordinator-" + run_id);
    const auto unloaded_path = root / "unloaded.sf" / "project.duckdb";
    const auto busy_path = root / "busy.sf" / "project.duckdb";
    const auto clock_path = root / "clock.sf" / "project.duckdb";
    const auto cancel_path = root / "cancel.sf" / "project.duckdb";
    const auto retry_path = root / "retry.sf" / "project.duckdb";
    const auto manual_multi_path = root / "manual-multi.sf" / "project.duckdb";
    const auto retry_success_path = root / "retry-success.sf" / "project.duckdb";
    const auto due_project_a_path = root / "due-project-a.sf" / "project.duckdb";
    const auto due_project_b_path = root / "due-project-b.sf" / "project.duckdb";
    const auto recovery_path = root / "recovery.sf" / "project.duckdb";
    const auto drift_path = root / "drift.sf" / "project.duckdb";
    const auto long_run_path = root / "long-run.sf" / "project.duckdb";
    const auto unloaded_data = streamfind::service::ResultStore::data_path_for_database(unloaded_path);
    const auto busy_data = streamfind::service::ResultStore::data_path_for_database(busy_path);
    const auto clock_data = streamfind::service::ResultStore::data_path_for_database(clock_path);
    const auto cancel_data = streamfind::service::ResultStore::data_path_for_database(cancel_path);
    const auto retry_data = streamfind::service::ResultStore::data_path_for_database(retry_path);
    const auto manual_multi_data = streamfind::service::ResultStore::data_path_for_database(manual_multi_path);
    const auto retry_success_data = streamfind::service::ResultStore::data_path_for_database(retry_success_path);
    const auto due_project_a_data = streamfind::service::ResultStore::data_path_for_database(due_project_a_path);
    const auto due_project_b_data = streamfind::service::ResultStore::data_path_for_database(due_project_b_path);
    const auto recovery_data = streamfind::service::ResultStore::data_path_for_database(recovery_path);
    const auto drift_data = streamfind::service::ResultStore::data_path_for_database(drift_path);
    const auto long_run_data = streamfind::service::ResultStore::data_path_for_database(long_run_path);
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::remove_all(unloaded_data, error);
    std::filesystem::remove_all(busy_data, error);
    std::filesystem::remove_all(clock_data, error);
    std::filesystem::remove_all(cancel_data, error);
    std::filesystem::remove_all(retry_data, error);
    std::filesystem::remove_all(manual_multi_data, error);
    std::filesystem::remove_all(retry_success_data, error);
    std::filesystem::remove_all(due_project_a_data, error);
    std::filesystem::remove_all(due_project_b_data, error);
    std::filesystem::remove_all(recovery_data, error);
    std::filesystem::remove_all(drift_data, error);
    std::filesystem::remove_all(long_run_data, error);

    try {
        std::filesystem::create_directories(root);
        verify_manual_multi_operation_run_with_scheduler_off(manual_multi_path);
        verify_multiple_loaded_projects_run_when_due(due_project_a_path, due_project_b_path);
        verify_unloaded_project_is_not_scheduled(unloaded_path);
        verify_standalone_operation_retains_due_run(busy_path);
        verify_interval_waits_for_long_scheduled_workflow(long_run_path);
        verify_injected_clock_dispatches_due_work(clock_path);
        verify_live_coordinator_coalesces_interval_drift(drift_path);
        verify_scheduled_cancellation_suspends(cancel_path);
        verify_bounded_scheduled_retry(retry_path);
        verify_scheduled_retry_can_complete(retry_success_path);
        verify_interrupted_scheduled_run_is_suspended_on_reopen(recovery_path);
        std::filesystem::remove_all(root, error);
        std::cout << "project runtime scheduler coordinator contract passed\n";
        return 0;
    } catch (const std::exception &exception) {
        std::filesystem::remove_all(root, error);
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
