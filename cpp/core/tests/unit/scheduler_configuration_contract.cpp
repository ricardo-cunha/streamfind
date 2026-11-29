#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "streamfind/project.hpp"
#include "streamfind/project_table_store.hpp"
#include "streamfind/service/scheduler_dispatch.hpp"
#include "../support/tmp_projects.hpp"

namespace streamfind::test_detail {

using streamfind::Json;

bool expect_invalid_configuration(streamfind::Project &project, const Json &configuration,
                                  std::int64_t revision, const std::string &label) {
    try {
        project.set_configuration(configuration, revision);
    } catch (const streamfind::Error &) {
        return true;
    }
    std::cerr << label << " was accepted\n";
    return false;
}

bool verify_interval_coalescing(const std::filesystem::path &project_path,
                                const std::filesystem::path &second_project_path) {
    const Json interval_settings{{"configuration_schema_version", 2},
        {"scheduler", Json{{"enabled", true}, {"execution_mode", "detailed"},
            {"trigger", Json{{"type", "interval"}, {"seconds", 10}}}}}};
    const std::string t0 = "2025-01-01 00:00:00";
    const std::string t9 = "2025-01-01 00:00:09";
    const std::string t10 = "2025-01-01 00:00:10";

    auto project = streamfind::Project::create({project_path, Json::object()});
    project.set_configuration(interval_settings, 1);
    if (!project.collect_due_schedule_occurrences(t0).empty() ||
        !project.collect_due_schedule_occurrences(t9).empty()) {
        std::cerr << "interval scheduler fired before its first period elapsed\n";
        return false;
    }

    auto due = project.collect_due_schedule_occurrences(t10);
    if (due.size() != 1) {
        std::cerr << "interval scheduler did not emit one occurrence at its due time\n";
        return false;
    }
    const auto occurrence = due.front();

    auto second_project = streamfind::Project::create({second_project_path, Json::object()});
    second_project.set_configuration(interval_settings, 1);
    second_project.collect_due_schedule_occurrences(t0);
    const auto second_due = second_project.collect_due_schedule_occurrences(t10);
    if (second_due.size() != 1) {
        std::cerr << "independent project did not become due at the same interval time\n";
        return false;
    }

    streamfind::WorkflowExecutionManager execution(project);
    execution.create(Json{{"launch_id", "manual-run-before-interval"}, {"trigger_kind", "manual"}});
    execution.transition(streamfind::ExecutionState::running);
    const Json admission{{"launch_id", "interval-run-after-manual"},
        {"execution_mode", occurrence.at("execution_mode")},
        {"trigger_kind", occurrence.at("trigger_kind")},
        {"schedule_id", occurrence.at("schedule_id")},
        {"schedule_generation", occurrence.at("schedule_generation")},
        {"occurrence_key", occurrence.at("occurrence_key")},
        {"attempt", occurrence.at("attempt")}};
    bool busy_rejected = false;
    try {
        execution.create(admission);
    } catch (const streamfind::Error &) {
        busy_rejected = true;
    }
    if (!busy_rejected) {
        std::cerr << "scheduler admitted a run while a manual workflow owned the project\n";
        return false;
    }

    due = project.collect_due_schedule_occurrences("2025-01-01 00:00:11");
    if (due.size() != 1 || due.front().at("occurrence_key") != occurrence.at("occurrence_key")) {
        std::cerr << "busy interval occurrence was discarded instead of retained\n";
        return false;
    }
    due = project.collect_due_schedule_occurrences("2025-01-01 00:00:20");
    if (due.size() != 1 || due.front().at("occurrence_key") != occurrence.at("occurrence_key")) {
        std::cerr << "missed interval deadlines were not coalesced into the retained occurrence\n";
        return false;
    }

    execution.transition(streamfind::ExecutionState::completed);
    due = project.collect_due_schedule_occurrences("2025-01-01 00:00:21");
    if (due.size() != 1 || due.front().at("occurrence_key") != occurrence.at("occurrence_key")) {
        std::cerr << "retained interval occurrence was not available after the busy run completed\n";
        return false;
    }
    execution.create(admission);
    execution.transition(streamfind::ExecutionState::running);
    execution.transition(streamfind::ExecutionState::completed);

    if (!project.collect_due_schedule_occurrences("2025-01-01 00:00:29").empty()) {
        std::cerr << "coalesced interval scheduling did not advance to the next future slot\n";
        return false;
    }
    due = project.collect_due_schedule_occurrences("2025-01-01 00:00:30");
    if (due.size() != 1 || due.front().at("occurrence_key") == occurrence.at("occurrence_key")) {
        std::cerr << "interval scheduler did not resume at the first future slot after the coalesced run\n";
        return false;
    }
    return true;
}

bool verify_settings_changes_wait_for_active_occurrence(const std::filesystem::path &completion_path,
                                                        const std::filesystem::path &retry_path) {
    auto completion_project = streamfind::Project::create({completion_path, Json::object()});
    const Json initial{{"configuration_schema_version", 2},
        {"scheduler", Json{{"enabled", true}, {"execution_mode", "detailed"},
            {"trigger", Json{{"type", "interval"}, {"seconds", 10}}}}}};
    completion_project.set_configuration(initial, 1);
    auto due = completion_project.collect_due_schedule_occurrences("2025-01-01 00:00:00");
    if (due.empty()) due = completion_project.collect_due_schedule_occurrences("2025-01-01 00:00:10");
    if (due.size() != 1) {
        std::cerr << "active-settings contract could not create its initial scheduled occurrence\n";
        return false;
    }
    const auto original_generation = due.front().at("schedule_generation").get<std::int64_t>();
    streamfind::WorkflowExecutionManager completion_execution(completion_project);
    const Json admission{{"launch_id", "active-settings-completion"},
        {"execution_mode", due.front().at("execution_mode")}, {"trigger_kind", due.front().at("trigger_kind")},
        {"schedule_id", due.front().at("schedule_id")}, {"schedule_generation", original_generation},
        {"occurrence_key", due.front().at("occurrence_key")}, {"attempt", due.front().at("attempt")}};
    completion_execution.create(admission);
    completion_execution.transition(streamfind::ExecutionState::running);
    const Json replacement{{"configuration_schema_version", 2},
        {"scheduler", Json{{"enabled", true}, {"execution_mode", "pipeline"},
            {"trigger", Json{{"type", "after_completion"}, {"delay_seconds", 7}}}}}};
    completion_project.set_configuration(replacement, 2);
    auto state = completion_project.get_scheduler_state().at("scheduler");
    if (std::stoll(state.at("generation").get<std::string>()) != original_generation ||
        Json::parse(state.at("definition").get<std::string>()).value("execution_mode", std::string{}) != "detailed") {
        std::cerr << "changing settings replaced the active occurrence definition prematurely\n";
        return false;
    }
    completion_execution.transition(streamfind::ExecutionState::completed);
    state = completion_project.get_scheduler_state().at("scheduler");
    if (std::stoll(state.at("generation").get<std::string>()) != original_generation + 1 ||
        Json::parse(state.at("definition").get<std::string>()).value("execution_mode", std::string{}) != "pipeline" ||
        state.at("next_due").is_null()) {
        std::cerr << "the saved settings were not applied as the next recurrence after completion\n";
        return false;
    }
    due = completion_project.collect_due_schedule_occurrences(state.at("next_due").get<std::string>());
    if (due.size() != 1 || due.front().at("execution_mode") != "pipeline") {
        std::cerr << "the next recurrence did not use the replacement scheduler settings\n";
        return false;
    }

    auto retry_project = streamfind::Project::create({retry_path, Json::object()});
    auto retry_settings = initial;
    retry_settings["scheduler"]["retry_policy"] = Json{{"max_retries", 1}, {"retry_delay_seconds", 1}};
    retry_project.set_configuration(retry_settings, 1);
    auto retry_due = retry_project.collect_due_schedule_occurrences("2025-01-01 00:00:00");
    if (retry_due.empty()) retry_due = retry_project.collect_due_schedule_occurrences("2025-01-01 00:00:10");
    if (retry_due.size() != 1) {
        std::cerr << "active-retry contract could not create its initial scheduled occurrence\n";
        return false;
    }
    const auto retry_generation = retry_due.front().at("schedule_generation").get<std::int64_t>();
    streamfind::WorkflowExecutionManager retry_execution(retry_project);
    const Json retry_admission{{"launch_id", "active-settings-first-attempt"},
        {"execution_mode", retry_due.front().at("execution_mode")}, {"trigger_kind", retry_due.front().at("trigger_kind")},
        {"schedule_id", retry_due.front().at("schedule_id")}, {"schedule_generation", retry_generation},
        {"occurrence_key", retry_due.front().at("occurrence_key")}, {"attempt", retry_due.front().at("attempt")}};
    retry_execution.create(retry_admission);
    retry_execution.transition(streamfind::ExecutionState::running);
    Json replacement_retry = replacement;
    replacement_retry["scheduler"]["trigger"] = Json{{"type", "interval"}, {"seconds", 20}};
    replacement_retry["scheduler"]["retry_policy"] = Json{{"max_retries", 0}, {"retry_delay_seconds", 1}};
    retry_project.set_configuration(replacement_retry, 2);
    retry_execution.transition(streamfind::ExecutionState::failed);
    state = retry_project.get_scheduler_state().at("scheduler");
    if (std::stoll(state.at("generation").get<std::string>()) != retry_generation ||
        state.at("retry_count") != "1") {
        std::cerr << "an active occurrence did not retain its original retry policy\n";
        return false;
    }
    retry_due = retry_project.collect_due_schedule_occurrences(state.at("next_due").get<std::string>());
    if (retry_due.size() != 1 || retry_due.front().at("attempt") != 2 ||
        retry_due.front().at("execution_mode") != "detailed") {
        std::cerr << "an active occurrence retry did not retain its original execution settings\n";
        return false;
    }
    auto second_admission = retry_admission;
    second_admission["launch_id"] = "active-settings-retry-attempt";
    second_admission["attempt"] = retry_due.front().at("attempt");
    retry_execution.create(second_admission);
    retry_execution.transition(streamfind::ExecutionState::running);
    retry_execution.transition(streamfind::ExecutionState::completed);
    state = retry_project.get_scheduler_state().at("scheduler");
    if (std::stoll(state.at("generation").get<std::string>()) != retry_generation + 1 ||
        Json::parse(state.at("definition").get<std::string>()).value("execution_mode", std::string{}) != "pipeline") {
        std::cerr << "replacement settings were not applied after the active occurrence retries finished\n";
        return false;
    }
    return true;
}

bool verify_fair_scheduler_dispatch() {
    using Request = std::pair<std::string, streamfind::Json>;
    std::vector<Request> due{
        {"project-d", streamfind::Json{{"occurrence", 1}}},
        {"project-b", streamfind::Json{{"occurrence", 1}}},
        {"project-c", streamfind::Json{{"occurrence", 1}}},
        {"project-a", streamfind::Json{{"occurrence", 1}}}};
    std::vector<std::string> launched;
    std::string cursor;
    const auto fake_launcher = [&](const Request &request) { launched.push_back(request.first); };
    const auto session_id = [](const Request &request) -> const std::string & { return request.first; };

    for (int tick = 0; tick < 2; ++tick) {
        const auto batch = streamfind::service::scheduler_detail::fair_dispatch_batch(
            due, cursor, 2, session_id);
        if (batch.size() != 2) {
            std::cerr << "scheduler dispatcher did not respect its bounded batch size\n";
            return false;
        }
        for (const auto &request : batch) {
            fake_launcher(request);
            cursor = request.first;
        }
    }
    if (launched != std::vector<std::string>{"project-a", "project-b", "project-c", "project-d"}) {
        std::cerr << "scheduler dispatch batches did not rotate fairly and deterministically\n";
        return false;
    }

    // Requests come only from loaded projects; unloaded project-e is not admitted.
    const auto loaded_batch = streamfind::service::scheduler_detail::fair_dispatch_batch(
        due, cursor, 8, session_id);
    for (const auto &request : loaded_batch) fake_launcher(request);
    if (std::find(launched.begin(), launched.end(), "project-e") != launched.end()) {
        std::cerr << "scheduler dispatcher admitted a project absent from the loaded-project set\n";
        return false;
    }
    return true;
}

bool verify_project_reads_wait_for_table_transactions(const std::filesystem::path &path) {
    auto project = streamfind::Project::create({path, Json::object()});
    std::atomic_bool transaction_entered{false};
    std::atomic_bool reader_failed{false};
    std::thread transaction([&] {
        streamfind::ProjectTableStore::transaction(project, {}, [&](streamfind::ProjectTableStore &tables) {
            static_cast<void>(tables.scalar("SELECT 1"));
            transaction_entered.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        });
    });
    while (!transaction_entered.load(std::memory_order_acquire))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::thread reader([&] {
        try {
            static_cast<void>(project.get_scheduler_state(1, 0));
        } catch (...) {
            reader_failed.store(true, std::memory_order_release);
        }
    });
    transaction.join();
    reader.join();
    if (reader_failed.load(std::memory_order_acquire)) {
        std::cerr << "project database read failed while another transaction was active\n";
        return false;
    }
    return true;
}

}  // namespace streamfind::test_detail

using streamfind::Json;

int main() {
    if (!streamfind::test_detail::verify_fair_scheduler_dispatch()) return 1;
    const auto project_path = streamfind::test::tmp_projects_dir() / "scheduler-configuration-contract.sf";
    const auto copy_path = streamfind::test::tmp_projects_dir() / "scheduler-configuration-copy-contract.sf";
    std::error_code error;
    std::filesystem::remove(project_path, error);
    std::filesystem::remove(copy_path, error);
    const auto interval_path = streamfind::test::tmp_projects_dir() / "scheduler-interval-contract.sf";
    const auto second_interval_path = streamfind::test::tmp_projects_dir() / "scheduler-interval-second-contract.sf";
    const auto concurrent_access_path = streamfind::test::tmp_projects_dir() / "scheduler-concurrent-access-contract.sf";
    const auto active_completion_path = streamfind::test::tmp_projects_dir() / "scheduler-active-settings-completion-contract.sf";
    const auto active_retry_path = streamfind::test::tmp_projects_dir() / "scheduler-active-settings-retry-contract.sf";
    std::filesystem::remove(interval_path, error);
    std::filesystem::remove(second_interval_path, error);
    std::filesystem::remove(concurrent_access_path, error);
    std::filesystem::remove(active_completion_path, error);
    std::filesystem::remove(active_retry_path, error);
    if (!streamfind::test_detail::verify_project_reads_wait_for_table_transactions(concurrent_access_path)) return 1;
    if (!streamfind::test_detail::verify_interval_coalescing(interval_path, second_interval_path)) return 1;
    if (!streamfind::test_detail::verify_settings_changes_wait_for_active_occurrence(active_completion_path, active_retry_path)) return 1;

    {
        auto project = streamfind::Project::create({project_path, Json::object()});
        const auto initial = project.get_configuration();
        const auto initial_settings = initial.at("scheduler");
        if (initial.at("configuration_schema_version") != 2 ||
            initial.at("configuration_revision") != 1 ||
            initial_settings.at("enabled") != false ||
            initial_settings.at("execution_mode") != "detailed" ||
            initial_settings.at("trigger") != Json{{"type", "interval"}, {"seconds", 300}}) {
            std::cerr << "new project did not receive the single disabled scheduler configuration\n";
            return 1;
        }

        const Json after_completion{{"configuration_schema_version", 2},
            {"scheduler", Json{{"enabled", true}, {"execution_mode", "pipeline"},
                {"trigger", Json{{"type", "after_completion"}, {"delay_seconds", 5}}},
                {"retry_policy", Json{{"max_retries", 2}, {"retry_delay_seconds", 30}}}}}};
        const auto saved = project.set_configuration(after_completion, 1);
        if (saved.at("configuration_revision") != 2 ||
            saved.at("scheduler") != after_completion.at("scheduler")) {
            std::cerr << "scheduler settings were not saved as one complete object\n";
            return 1;
        }

        auto invalid_interval = after_completion;
        invalid_interval["scheduler"]["trigger"] = Json{{"type", "interval"}, {"seconds", 0}};
        if (!streamfind::test_detail::expect_invalid_configuration(project, invalid_interval, 2, "zero-length interval")) return 1;

        auto multiple_schedules = after_completion;
        multiple_schedules["scheduler"]["schedules"] = Json::array({Json::object(), Json::object()});
        if (!streamfind::test_detail::expect_invalid_configuration(project, multiple_schedules, 2, "multiple schedules")) return 1;

        if (!streamfind::test_detail::expect_invalid_configuration(project, after_completion, 1, "stale configuration revision")) return 1;
        if (project.get_configuration().at("configuration_revision") != 2) {
            std::cerr << "a rejected update changed the stored configuration revision\n";
            return 1;
        }

        const auto runtime_state = project.get_scheduler_state();
        if (runtime_state.contains("schedules") || !runtime_state.at("scheduler").is_object() ||
            runtime_state.at("scheduler").contains("schedule_id")) {
            std::cerr << "scheduler status exposes a schedules collection or internal schedule ID\n";
            return 1;
        }

        auto copy = project.copy({copy_path, Json::object()});
        const auto copied_settings = copy.get_configuration().at("scheduler");
        if (copied_settings.at("enabled") != false ||
            !copy.get_scheduler_state().at("scheduler").is_null() ||
            !copy.get_scheduler_state().at("run_history").empty()) {
            std::cerr << "project copy inherited scheduler enablement or runtime history\n";
            return 1;
        }

        auto immediate = after_completion;
        immediate["scheduler"]["trigger"]["delay_seconds"] = 0;
        project.set_configuration(immediate, 2);
        const auto due = project.collect_due_schedule_occurrences();
        if (due.size() != 1 || due.front().at("trigger_kind") != "after_completion") {
            std::cerr << "enabled after-completion scheduler did not produce exactly one due occurrence\n";
            return 1;
        }
        const auto &occurrence = due.front();
        const Json admission{{"launch_id", "scheduler-contract-launch"},
            {"execution_mode", occurrence.at("execution_mode")},
            {"trigger_kind", occurrence.at("trigger_kind")},
            {"schedule_id", occurrence.at("schedule_id")},
            {"schedule_generation", occurrence.at("schedule_generation")},
            {"occurrence_key", occurrence.at("occurrence_key")},
            {"attempt", occurrence.at("attempt")}};
        streamfind::WorkflowExecutionManager execution(project);
        const auto accepted = execution.create(admission);
        if (accepted.value("already_accepted", true) ||
            accepted.value("launch_id", std::string{}) != "scheduler-contract-launch") {
            std::cerr << "first scheduled admission was not accepted with its stable launch ID\n";
            return 1;
        }
        auto duplicate_request = admission;
        duplicate_request["launch_id"] = "duplicate-launch-must-not-replace-original";
        const auto duplicate = execution.create(duplicate_request);
        if (!duplicate.value("already_accepted", false) ||
            duplicate.value("launch_id", std::string{}) != "scheduler-contract-launch" ||
            project.get_scheduler_state().at("run_history").size() != 1) {
            std::cerr << "repeated occurrence admission created a duplicate launch or run-history row\n";
            return 1;
        }
        execution.transition(streamfind::ExecutionState::running);
        execution.transition(streamfind::ExecutionState::completed);
        const auto completed_state = project.get_scheduler_state();
        if (completed_state.at("run_history").size() != 1 ||
            completed_state.at("run_history").front().at("outcome") != "completed") {
            std::cerr << "scheduled terminal outcome was not persisted to run history\n";
            return 1;
        }

        auto next_due = completed_state.at("scheduler").at("next_due").get<std::string>();
        auto retry_occurrences = project.collect_due_schedule_occurrences(next_due);
        if (retry_occurrences.size() != 1 || retry_occurrences.front().at("attempt") != 1) {
            std::cerr << "after-completion success did not schedule the next occurrence\n";
            return 1;
        }
        for (int attempt = 1; attempt <= 3; ++attempt) {
            const auto &retry_occurrence = retry_occurrences.front();
            if (retry_occurrence.at("attempt") != attempt) {
                std::cerr << "scheduled retry attempt number was not advanced correctly\n";
                return 1;
            }
            Json retry_admission{{"launch_id", "scheduler-retry-launch-" + std::to_string(attempt)},
                {"execution_mode", retry_occurrence.at("execution_mode")},
                {"trigger_kind", retry_occurrence.at("trigger_kind")},
                {"schedule_id", retry_occurrence.at("schedule_id")},
                {"schedule_generation", retry_occurrence.at("schedule_generation")},
                {"occurrence_key", retry_occurrence.at("occurrence_key")},
                {"attempt", retry_occurrence.at("attempt")}};
            execution.create(retry_admission);
            execution.transition(streamfind::ExecutionState::running);
            execution.transition(streamfind::ExecutionState::failed);
            const auto failed_state = project.get_scheduler_state();
            if (attempt < 3) {
                if (failed_state.at("scheduler").at("lifecycle") != "active") {
                    std::cerr << "scheduler suspended before exhausting its configured retries\n";
                    return 1;
                }
                next_due = failed_state.at("scheduler").at("next_due").get<std::string>();
                if (!project.collect_due_schedule_occurrences("2000-01-01 00:00:00").empty()) {
                    std::cerr << "retry was admitted before retry_delay_seconds elapsed\n";
                    return 1;
                }
                retry_occurrences = project.collect_due_schedule_occurrences(next_due);
                if (retry_occurrences.size() != 1 || retry_occurrences.front().at("attempt") != attempt + 1) {
                    std::cerr << "scheduler did not produce the next bounded retry attempt\n";
                    return 1;
                }
            } else if (failed_state.at("scheduler").at("lifecycle") != "suspended") {
                std::cerr << "scheduler did not suspend after exhausting configured retries\n";
                return 1;
            }
        }
        const auto reactivated = project.set_configuration(immediate, 3);
        if (reactivated.at("configuration_revision") != 4 ||
            project.get_scheduler_state().at("scheduler").at("lifecycle") != "active") {
            std::cerr << "saving scheduler settings did not reactivate a suspended scheduler\n";
            return 1;
        }
        auto resumed_occurrences = project.collect_due_schedule_occurrences();
        if (resumed_occurrences.size() != 1 || resumed_occurrences.front().at("attempt") != 1) {
            std::cerr << "reactivated after-completion scheduler did not seed a fresh first occurrence\n";
            return 1;
        }
        const auto resumed_occurrence = resumed_occurrences.front();
        Json resumed_admission{{"launch_id", "scheduler-cancelled-run"},
            {"execution_mode", resumed_occurrence.at("execution_mode")},
            {"trigger_kind", resumed_occurrence.at("trigger_kind")},
            {"schedule_id", resumed_occurrence.at("schedule_id")},
            {"schedule_generation", resumed_occurrence.at("schedule_generation")},
            {"occurrence_key", resumed_occurrence.at("occurrence_key")},
            {"attempt", resumed_occurrence.at("attempt")}};
        execution.create(resumed_admission);
        execution.transition(streamfind::ExecutionState::running);
        execution.transition(streamfind::ExecutionState::cancelling);
        execution.transition(streamfind::ExecutionState::cancelled);
        if (project.get_scheduler_state().at("scheduler").at("lifecycle") != "suspended") {
            std::cerr << "cancelling a scheduled run did not suspend its recurrence\n";
            return 1;
        }
        project.set_configuration(immediate, 4);
        if (project.get_scheduler_state().at("scheduler").at("lifecycle") != "active" ||
            project.collect_due_schedule_occurrences().size() != 1) {
            std::cerr << "saving settings after cancellation did not start a fresh scheduler generation\n";
            return 1;
        }
    }

    {
        auto reopened = streamfind::Project::open({project_path, Json::object()});
        const auto configuration = reopened.get_configuration();
        if (configuration.at("configuration_revision") != 5 ||
            configuration.at("scheduler").at("trigger").at("type") != "after_completion" ||
            configuration.at("scheduler").at("trigger").at("delay_seconds") != 0 ||
            configuration.at("scheduler").at("retry_policy").at("max_retries") != 2) {
            std::cerr << "scheduler settings did not survive project reopen\n";
            return 1;
        }
    }

    std::cout << "Scheduler configuration contract passed\n";
    return 0;
}
