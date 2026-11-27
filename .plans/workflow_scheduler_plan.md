# Project workflow scheduler

## Outcome and boundaries

The user can run a loaded project workflow once on demand, or enable its scheduler for a configured interval or after-completion recurrence. The service owns the clock, admission to the runtime, cancellation and recovery. The project owns its schedule definitions, run state and history. Within a run, each operation uses its configured parameters and publishes its typed outputs. Closing the app window alone does not disarm a project that remains loaded in the service.

**Version 0.9.0 supports project metadata.** The future release that introduces typed project configuration will remove the arbitrary project metadata field and its public interfaces. Workflow metadata will remain the descriptive record for the saved workflow. Configuration edits must preserve the workflow definition revision and result validity.

Version one targets one saved workflow per project, one service owning an open project, bounded workflow runs. Defer cron/DST rules, cross-project events, distributed leadership and permanently connected subscriptions.

## Start from the current code

| Existing owner | What to reuse or change |
| --- | --- |
| `cpp/service/src/service_server.cpp` | The workflow start and cancel routes already call the runtime manager. Own one scheduler coordinator for the service lifetime and expose project-scoped configuration and status through the existing transport. |
| `cpp/service/include/streamfind/service/project_runtime_manager.hpp` and its implementation in `cpp/service/src/` | Reuse create/open/close, save_workflow, start_workflow and cancel_workflow. Today start_workflow takes a session and execution mode, checks both operation and workflow activity under the manager mutex, sets queued state and spawns a thread. It returns a state string. Extend this admission path for scheduled starts. |
| `cpp/core/src/project.cpp` | Use the project database owner for schema changes and transactions. WORKFLOW_EXECUTION and WORKFLOW_EXECUTION_STEP hold current execution state. Inspect create/reset/reopen behavior before adding correlation. They are insufficient as a historical schedule ledger. |
| `cpp/service/src/worker_supervisor.cpp` and the runtime worker request path | Execute nodes through the ordinary supervised workflow worker path. The scheduler needs only admission and terminal workflow outcomes. |
| `cpp/core/src/api.cpp`, `cpp/core/src/mcp.cpp`, `cpp/core/semantic/` | Follow the existing project command and catalogue conventions for public tools. The service is the single implementation of validation and mutations. |

## Project configuration contract

### Replace project metadata in the configuration release

1. Inventory uses of `PROJECT.metadata`, including project creation, description, copying, service routes, clients, tests and documentation. Distinguish project annotations from `workflow.metadata` and result metadata when updating callers.
2. Version the project storage schema. For an existing project being converted, initialize scheduling Off with no schedules. Use the same defaults for fresh projects. Existing annotation keys have no defined mapping to settings. Before shipping the schema change, document the supported source versions and the disposition of nonempty annotations. Until a preservation or export path is agreed, reject conversion of a nonempty field before modifying the project. Apply the approved conversion, column removal and schema version update atomically.
3. Deliver `get_project_configuration` and `set_project_configuration` with the new storage contract. Remove `get_project_metadata`, `set_project_metadata`, the `project_metadata` creation argument, and the project annotation field in descriptors. Update the API, MCP discovery, service, semantic catalogue and clients together. Reject retired write arguments explicitly so callers cannot mistake discarded annotations for a successful write. Keep the workflow metadata tools for editing names and descriptions.
4. Verify a new project, a project with empty annotations, and a project with nonempty annotations under the documented conversion policy. Check rollback on failure, effective defaults after reopen, and preservation of workflow metadata and results. Confirm MCP discovery lists the configuration and workflow metadata tools and omits the retired project metadata tools.

Implement a getter that resolves defaults, and a compare-and-replace setter that accepts the complete settings and the last configuration revision. Store the schema version and revision separately from workflow.version and definition_revision. In the fresh project creation transaction, persist schema 1, configuration revision 1, scheduler.enabled = false and an empty schedules array. All creation entry points persist these values without queuing a run. On open, read the stored settings, including an intentionally empty schedule list. Default execution mode is detailed. Default retry policy is zero retries with a 30-second delay. Write the validated replacement and increment the revision in one transaction. Return the new effective configuration. A stale revision returns conflict with the current revision and writes nothing.

Initial configuration for a new project:

```json
{
  "configuration_schema_version": 1,
  "configuration_revision": 1,
  "scheduler": {
    "enabled": false,
    "default_retry_policy": {"max_retries": 0, "retry_delay_seconds": 30},
    "schedules": []
  }
}
```

Accept unique nonempty schedule IDs, the saved workflow ID, a boolean schedule enabled flag (default false), execution_mode detailed or pipeline, one trigger, and an optional complete retry_policy override for after_completion. Reject unknown fields, missing references, negative counts and zero or negative periods. Apply project enablement AND schedule enablement. Folder paths, glob filters and settling time belong to the watcher node's validated parameters. Validate the target workflow identity on save, open and admission. Report a missing workflow as a schedule diagnostic.

### Trigger rules

| Trigger object | First occurrence | Subsequent behavior |
| --- | --- | --- |
| `{"type":"interval","seconds":300}` | On first activation persist an anchor and set next due to anchor + period. | Fixed rate. If busy, record a skip. After downtime account for missed slots in one summary and advance to the first future slot. Never enqueue a backlog. |
| `{"type":"after_completion","delay_seconds":5}` | First activation seeds one run. Busy leaves the seed pending. | Only the terminal outcome of this schedule's own run advances it. Success schedules the next run after the delay. Failure retries after retry_delay_seconds up to max_retries, then suspends. Success resets retries. Cancellation stops the chain until explicitly rearmed. Require a positive retry delay and a bounded coordinator dispatch rate even for zero success delay. |

Manual workflow starts remain immediate through the existing service route, including when scheduling is disabled. They compete for the same execution slot and leave the configuration and recurrence timing unchanged. Disabling stops future admissions, preserves accepted pending work, and lets an active run finish. Re-enable resumes pending work and applies the trigger's downtime rule. Cancel is an explicit action against the matching active run. Disallow deleting a schedule with an active run. On deletion, mark pending work discarded and retain its history. Reserve deleted IDs while history exists. Persist UTC timestamps, use a monotonic clock for waiting, and recompute deadlines after each wake.

### Scheduler switch and settings editor on each project card

Provide separate **Run once**, **Scheduler On/Off** and **Scheduler settings** controls on each project card. Run once calls the normal workflow start route for that project and reports admission, validation or busy status. It works with the switch Off. Do not write a schedule or queue a retry for this action. Make the switch keyboard-accessible. Show the committed project-level value of `scheduler.enabled`. On activates the configured, enabled recurrence for the loaded project. If the user tries to switch On without an enabled recurrence, open settings so they can choose one. Persist On only after they confirm a valid recurrence. Enforce the same validation for API callers. Off prevents new scheduled starts and allows an admitted run to finish. Individual schedule flags survive both transitions.

Toggling the switch saves immediately through the project configuration service to that project's DuckDB. Change only the master flag in the complete configuration and submit its current revision. While the request is pending, disable repeat clicks. Apply the returned configuration to the card and refresh its revision. On failure or conflict, show the error and reload the committed value. The settings dialog uses the same stored flag and revision checks.

1. Add a **Scheduler settings** action beside the other actions in `ProjectCard` in `frontend/src/application/App.tsx`. Pass the selected `ProjectSession` to the editor. Include the project name in the button's accessible label and the dialog title so users can identify the project they are editing.
2. On open, fetch that project's effective configuration and revision through the frontend service client. Initialize a local form draft from the response. Bind requests to the selected session and discard late responses after the dialog closes or the project changes.
3. Provide controls for project scheduler enablement and the default retry policy. Let users add, edit, enable, disable and remove schedules for the saved workflow. Show the fields for the selected trigger: period in seconds for a fixed interval, or completion delay and optional retry override for an after-completion schedule. Include execution mode and retain existing schedule IDs when editing. Watcher paths and file filters are edited on the workflow node.
4. **Save** submits the complete configuration with the revision loaded by the editor. The service validates it, commits it to that project's DuckDB database and returns the effective settings and new revision. Report success only after that response, then let the service coordinator apply the committed settings. **Cancel** discards the local draft. On validation or storage failure keep the editor open. On a revision conflict preserve the draft and let the user review the latest saved values before resubmitting.
5. Extend the project card tests in `frontend/src/application/App.test.tsx` to cover selecting the correct session, cancel, save and conflict handling. In the packaged app, open two projects and save a changed interval on the first card. Close and reopen that project, verify the editor and configuration API both report the saved interval, and check the second project's settings and revision. Verify that creating, saving and reopening a fresh project leaves the switch Off and the run count at zero. Click Run once on a valid workflow and assert one start with scheduling still Off. Save an enabled five-minute interval with the master switch Off, then turn it On. Verify the first scheduled start is due five minutes later and switching Off prevents subsequent starts. Check that a failed or conflicting toggle preserves the committed state.

## Worked example: scheduled folder import

Configure the project to run its workflow every 300 seconds. In the graph, configure a folder watcher with the directory, filename pattern, and what counts as new. Connect its file-list output to a batch importer. Both a manual start and an admitted timer tick execute this same graph. A file arriving between ticks becomes eligible at the next scan. Opening a project restores its saved scheduling preference.

1. **Start the workflow.** The coordinator checks the due time and project availability and calls the normal start path. It can make this decision without opening the directory or inspecting the graph's node types.
2. **Evaluate the watcher once.** At its ordinary step, the watcher performs a bounded scan using its saved parameters. It publishes the matching paths as a typed collection, including a valid empty collection when the scan succeeds with zero matches. An unreadable directory is a step error. For a “new since previous scan” mode, the operation defines first-run behavior (include existing files or establish a baseline), file readiness, batch limits, and checkpoint identity per project and node instance. Apply the same rules on a manual run.
3. **Process that output.** A batch importer that accepts an empty list can complete successfully with zero items. If the user wants to skip the importer entirely or take another branch, an explicit workflow condition must control that branch. An empty collection is valid data. It neither fails the workflow nor suppresses independent branches. Bind inputs to this run's output, including when a previous run found files.
4. **Record the outcome.** A successful scan with no files is a completed workflow run. A skipped interval tick because the project was busy is a schedule decision with no workflow run. Expose these separately so users can tell whether the directory was scanned.

For example, with a five-minute interval and a pattern of `*.mzML`, a 10:00 scan can return zero rows. If a matching file and a text file arrive at 10:02, the 10:05 scan returns only the matching file once it satisfies the watcher's readiness policy. If that tick is skipped because a workflow is active, the next admitted scan applies the same parameters. Polling can observe only files still present when a scan runs.

**Operation state and retries.** For incremental detection, define whether the checkpoint means “emitted” or “processed.” For “emitted,” durably publish the file batch before advancing the cursor and retain the batch for retry if a consumer fails. For “processed,” advance only on explicit acknowledgement of successful consumption. Document the selected contract in the operation definition, including behavior on failure, restart and parameter changes. A partial scan or inaccessible folder must not advance past unseen files. Keep this state and retry policy for files in the workflow/operation layer.

### Workflow logic as a separate runtime feature

The current graph rejects connection cycles in `Workflow::validate` in `cpp/core/src/project.cpp`. Treat general branches and loops as proposed runtime work. Frequency scheduling can ship with an ordinary batch consumer that handles zero items.

- **If.** Define a condition over current-run inputs, for example `count(files) > 0`. The runtime must dispatch only the selected branch, record inactive steps as skipped, and define how a join resolves inputs from the selected branch. A node that merely outputs a boolean is insufficient to suppress a downstream side effect.
- **For each.** Evaluate a bounded collection once and execute an explicitly scoped body for each item. An empty collection executes the body zero times. Define iteration identity for progress, caching and retries, a maximum iteration count, and cancellation between items. Keep the outer graph acyclic.
- **Acceptance.** Run the same fixture manually and on a timer in both execution modes. Verify zero versus two matches, skipped side effects, an independent branch, iteration failure and cancellation. The coordinator uses only the overall workflow outcome for scheduling.

## Admission, persistence and crash recovery

Store configuration and scheduler tables in the owning project's DuckDB database behind project accessors. The service exclusively manages their scheduler semantics. Project-local storage gives each project durable state and history even when its session ID changes. A project copy gets copied definitions, disabled scheduling, fresh state and no schedule history. Implement atomic creation/initialization for supported existing projects using the project schema policy.

| Logical record | Minimum fields and uniqueness |
| --- | --- |
| Configuration | Singleton schema version, configuration revision, settings JSON. |
| Schedule state | Schedule ID and generation, lifecycle, next due or interval anchor, retry count, active occurrence ID and last diagnostic. |
| Schedule occurrence | Unique (schedule ID, generation, trigger occurrence key), due time and status. Use the interval slot or predecessor run/attempt as appropriate. |
| Run history | Unique launch ID, occurrence and attempt, workflow ID and definition revision at admission, trigger kind, execution mode, start/finish UTC, outcome, redacted error. Retain terminal summaries across schedule edits/deletion. |

Use a single service coordinator with a condition variable and a queue of open/close, config-save, workflow-save, due and terminal notifications. Take bounded batches in oldest-due order with fair turns across projects. Never hold a scheduler lock while joining a worker, invoking the runtime or running plugin code. Route all starts, including manual and standalone operation starts, through the manager's existing project-level exclusion checks. For scheduled starts, at the locked admission boundary recheck loaded generation, both enable flags, schedule generation, valid workflow binding and busy state. Serialize close/config changes with admission so a stale wake cannot start work.

**Close the crash window before enabling automatic starts.** Today the worker thread creates the workflow execution record after start_workflow has queued it. Extend the common admission path to generate/accept a stable launch ID and transactionally claim the occurrence, write run history and persist the correlated queued execution *before* spawning the worker. Refactor the thread to use that execution instead of creating a second one. Return admission results (accepted with ID, already accepted, busy, invalid binding, closing) to the coordinator. Preserve existing service clients' response contracts. A repeated launch request for a claimed key returns the existing disposition. On spawn failure, persist the terminal failure and release the slot.

Update history and trigger advancement idempotently on every terminal path, including cancel-before-start, worker error and interruption. If execution completion and schedule advancement cannot share a transaction, retain durable completion evidence keyed by launch ID until reconciled. On opening a project, reconcile claims **before** arming timers. Resume unclaimed work. Attach to a provably live launch; reconcile completed ones from durable evidence. Mark abandoned or ambiguous launches interrupted and suspend for inspection. Never replay possible external side effects solely because a process died. This guarantees a single admission per occurrence/attempt, not exactly-once external processing.

Use a schedule generation when edits change execution semantics. Preserve the interval anchor on simple enable toggles. Record superseded pending work on semantic replacement, then arm the new definition. Process terminal notifications for an older generation against its history only. A workflow save must revalidate the binding before the next run; record which workflow revision actually ran. Pin one workflow snapshot for the entire admitted run, including worker requests.

**Cache behavior.** A watcher reads a changing directory even when its saved parameters are identical. The workflow runtime must execute live-source operations on every run in both detailed and pipeline mode. Compute downstream cache identity from the actual published input, including an empty batch or a changed file version. Keep side-effecting operations subject to their declared cache policy.

## Delivery order and acceptance gates

Implement each slice with its checks before building the next. Names below describe proposed public contracts.

1. **Project configuration and metadata removal.** Complete the replacement and conversion checks above. Test invalid trigger combinations, two competing configuration setters and project copies before enabling the scheduler.
2. **Reliable execution admission.** Extend the existing manager and execution store with launch IDs, durable claim, snapshot and terminal handling. Exercise manual runs first. Inject failure before transaction commit, after commit/before spawn, after terminal persistence and during close. Assert the same launch is never started twice and one project's claim cannot block another.
3. **Timer coordinator.** Register projects only after successful open/create. Reconcile on enable/config save and stop before close/destruction. Implement interval and after_completion with injected clocks and a fake launcher. Drive time explicitly in tests. Check default Off across reopen, interval drift/missed ticks, stopped projects, busy standalone operations, cancellation, bounded retries, and two schedules due together.
4. **Ordinary workflow fixture.** Exercise the scheduler first with a simple bounded workflow. For the folder-import scenario, implement the watcher in the owning plugin with declared parameters, file-list output and incremental state semantics. Connect an empty-aware batch consumer. Test two watcher instances with different filters, manual and timer starts, no matches, matches, failed scans, downstream retries and reopen. Track explicit branches and bounded iteration as separate runtime work.
5. **Public controls and project card editor.** Deliver the card switch, settings editor and two-project persistence check described above. Expose project-scoped schedule status and paginated history, including next due, pending count, active launch ID, trigger source, skips and last redacted error. Use the configuration setter for enable/disable and schedule edits. Make cancellation conditional on the expected active launch ID. Expose commands and examples through service/API/MCP and document them alongside existing workflow start/status. Keep node outputs, sensitive paths and credentials out of routine logs.
6. **Verify the installed path.** Register native contracts with CTest and run their narrow filters via sfdev. In an isolated worktree package, use the package CLI to start the service and MCP to configure a disposable .sf project. Request one manual run while scheduling is Off, a recurring bounded acquisition and a periodically scheduled folder import. Inspect actual outputs and history, including which files each run received. Close/reopen and restart the service, then check no duplicate runs, no activity for unloaded projects and independent histories. Repeat the folder scenario on Windows and Linux. Keep fixtures, watched files and logs under the worktree's tmp directory.

Completion requires manual single runs, interval schedules and after-completion schedules to work through the packaged service. A schedule is inspectable per project from configuration through trigger acceptance to workflow outcome. The same interval schedule must run an import workflow or an acquisition workflow through the same admission path.
