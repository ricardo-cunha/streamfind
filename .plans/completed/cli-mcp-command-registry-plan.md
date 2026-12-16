# Shared CLI and MCP command registry

**Status** Implementation complete; Windows package verification passed on 2026-11-30. The inventory reflects the checkout on 2026-11-30. Linux release-package verification remains a platform-specific follow-up when that release workflow is run.

## Implementation progress (2026-11-30)

- All semantic API commands now require a category, actionable guidance, and a typed result contract. The MCP contract test verifies that every advertised tool has a semantic command or operation, that every non-internal semantic command appears exactly once, and that the three intentionally filtered durable execution commands remain unadvertised. `get_plugins` and the other catalogue query tools are explicit semantic commands.
- Every public API command with a CLI counterpart now declares its CLI syntax in the semantic catalogue. The contract test rejects public commands missing that mapping; process-local developer task tools and the three service-internal execution records are documented exceptions.
- Direct operation schemas now include required `project_path` plus optional `operation_instance` and `inputs`; projection rejects collisions with those wrapper fields.
- Catalogue queries and scheduler settings now resolve through the shared API command binding for both CLI and MCP. The MCP adapter also uses shared API handlers for project create/describe/validation, workflow metadata, project audit/copy/close, workflow execution lifecycle, result queries, and dependency/demo actions; `connect` remains a deliberately session-scoped MCP exception.
- The API binding registry now exposes its registered IDs to the contract test. The test checks duplicate IDs, rejects bindings without semantic commands, and requires every public MCP command to have a common API binding except the explicitly scoped `connect` and embedded `dev_*` adapters. The service-internal execution records are rejected by public string lookup.
- The exposed-tool audit now requires semantic category and actionable guidance for every MCP tool, including catalogue-generated operation tools. It caught missing guidance for `streamfind.inputs.select_paths`; the operation now describes its JSON path-array input and explicitly states that it does not scan directories or read files. `get_plugins` is defined as package-wide operation-provider discovery and explicitly points to `get_project_plugins` for workflow-specific plugin usage.
- The complete native CTest suite passed (56/56). The refreshed Windows package at `tmp/packaged_build` passed the same suite. Its packaged MCP process listed 61 tools with zero missing semantic descriptions, categories, or guidance; a real `get_plugins` call returned the same five IDs as the packaged CLI.
- Packaged cross-interface checks used a disposable project: MCP wrote scheduler settings and CLI read the revision and settings; CLI then replaced the settings and MCP read back the new revision and interval. The packaged app browser smoke passed on port 8787, and a workflow run produced a `workflow.started` event over `/events`. The package service was stopped and its listening port released after the checks.
- The packaged CLI route `streamfind catalogue plugins` was exercised successfully and returned enabled plugin IDs. The MCP schema contract passed after these changes.
- CLI route resolution now reads `sf:cliSyntax` from the generated semantic catalogue and maps the route to the shared API binding. The native contract round-trips every registered public API command through that resolver and rejects duplicate, missing, or mismatched routes. Package CLI `catalogue plugins` and the scheduler CLI/MCP settings round-trip both passed after the resolver was added.
- The source-traced `service stop --port` inconsistency is fixed: `--port` is now accepted only by `service start`, and port parsing rejects trailing characters. The invalid stop invocation exits before service discovery or mutation.
- Revision conflicts retain their HTTP status, code, and expected/current revisions in the shared client. MCP preserves its `isError` signal and adds those fields under `structuredContent`; CLI preserves its nonzero exit and emits a structured JSON diagnostic on stderr. A real stale scheduler revision was verified through both packaged interfaces against the same service.
- CLI root help is generated from the semantic command catalogue, while service lifecycle help remains in the CLI because it is process-local. The packaged help lists the same semantic routes used for lookup.
- Final Windows verification: package build succeeded; all 56/56 CTest checks passed; packaged MCP lists 61 tools with zero missing semantic descriptions, categories, or guidance; `get_plugins` returned the five enabled providers; CLI root help listed semantic routes; scheduler settings round-tripped between CLI and MCP; stale revision details survived both adapters; `service stop --port` was rejected before dispatch. The package service started for these checks was stopped and port 8787 released.
- Implementation is complete for the registered shared command surface. CLI flag decoding and MCP result shaping remain adapter responsibilities; both operate on the canonical semantic/API command contracts, and their intentionally different protocol envelopes are covered at the shared-handler boundary. `connect`, service lifecycle, embedded developer task state, and the three filtered durable-execution records retain the documented scope exceptions. Linux release verification was not run in this Windows-only package cycle.

## Outcome and compatibility

A developer registers a public command once. The packaged CLI and MCP adapter obtain its arguments, descriptions, result contract and implementation from the same entry. A shell user can perform each shared action that an MCP client can perform. Use the existing MCP name as the stable command ID wherever one exists. Preserve existing public names and command lines.

Keep the service as the owner of project sessions, revision checks, workflow admission, cancellation, scheduler policy, persistence and result publication. Keep the browser on its current path. The app launcher invokes the packaged CLI to start or reuse the tray-managed service, then opens its published URL. The browser fetches its assets and calls the HTTP API directly. It subscribes to live events at `/events`. No browser command needs to travel through MCP or a CLI process. The registry can document an existing HTTP equivalent without introducing an HTTP route for every command.

## Current command inventory

The starting points are `cpp/core/semantic/commands.ttl`, `catalogue::tools_json()` in `cpp/core/src/catalogue.cpp`, and **both** `detail::tools()` and `Session::handle()` in `cpp/core/src/mcp.cpp`. The name array in `detail::command()` is only one part of dispatch. For example, `connect` already attaches the project and records the attachment in the MCP session before the general lookup. `close` calls the service to close the project specified by path. Preserve both effects. For CLI open, attach to the service and return the result in a single invocation. Subsequent commands identify the project by path.

| Command ID (`sf:commandId`) | Current MCP state | CLI mapping target |
| --- | --- | --- |
| `create` | Public | `project create` |
| `describe` | Public | `project describe` |
| `validate` | Public | `project validate` |
| `get_project_plugins` | Public | `project plugins` |
| `get_scheduler_settings` | Public | Existing `scheduler get` |
| `set_scheduler_settings` | Public | Existing `scheduler set` |
| `get_scheduler_state` | Public | Existing `scheduler status` |
| `get_workflow_metadata` | Public | `workflow metadata get` |
| `set_workflow_metadata` | Public | `workflow metadata set` |
| `get_workflow` | Public | `workflow get` |
| `get_workflow_execution` | Public | `workflow execution get` |
| `create_workflow_execution` | Filtered from MCP discovery | Record current availability; do not expose without an explicit decision |
| `get_execution` | Filtered from MCP discovery | Record current availability; do not expose without an explicit decision |
| `list_executions` | Filtered from MCP discovery | Record current availability; do not expose without an explicit decision |
| `transition_execution` | Public | `workflow execution transition` |
| `cancel_execution` | Public | `workflow execution cancel` |
| `set_workflow` | Public | `workflow set` |
| `validate_workflow` | Public | `workflow validate` |
| `run_workflow` | Public | `workflow run` |
| `get_audit_trail` | Public | `project audit` |
| `copy` | Public | `project copy` |
| `close` | Public | `project close` (closes the service project session) |
| `connect` | Listed and handled before the general lookup | `project open` (attach by path) |
| `add_operation` | Public | `workflow operation add` |
| `connect_operations` | Public | `workflow connection add` |
| `get_result_inventory` | Public | `result list` |
| `get_current_result_inventory` | Public | `result current` |
| `request_result` | Public | `result get` |
| `resolve_operation_inputs` | Public | `workflow operation inputs` |

### Commands assembled in C++ and packaged developer tools

| Current MCP names | CLI target or existing owner | Behavior to carry forward |
| --- | --- | --- |
| `get_plugins`, `get_modules`, `get_operations`, `get_operation` | Proposed `catalogue plugins`, `catalogue modules`, `catalogue operations`, `catalogue operation` | Query the enabled operation catalogue. Preserve required plugin scope where applicable, module/search filters and the full operation definition. `project plugins` describes the plugins represented in one saved workflow. |
| `list_workflow_demos` | Proposed `workflow demos` | Use the enabled package plugin roots and return workflows together with per-file diagnostics. |
| `run_operation` | Proposed `operation run` | Preserve explicit inputs, integer node identity, saved parameters and the ambiguous-node error. Return service acceptance immediately and support polling. |
| `get_dependencies`, `install_dependencies` | Proposed `dependency list`, `dependency install` | Preserve provider availability, existing filter behavior and explicit network consent. Verify advertised fields against actual use before promising a filter. |
| `dev_doctor`, `dev_list`, `dev_inspect` | Existing `streamfind dev doctor\|list\|inspect` | Use the embedded developer framework and its package/SDK resolution. |
| `dev_plugin_create`, `dev_plugin_add_operation`, `dev_plugin_build`, `dev_plugin_test`, `dev_plugin_validate`, `dev_plugin_package`, `dev_plugin_install`, `dev_plugin_activate` | Existing `dev plugin <verb>` | Preserve positional arguments, flags and JSON output of the packaged dispatcher. The CLI verb for adding an operation is `add-operation`. |
| `dev_plugin_rebuild` | Existing `dev rebuild` | Preserve the top-level spelling in the embedded dispatcher. |
| `dev_viewer_create`, `dev_viewer_build`, `dev_viewer_test`, `dev_viewer_validate`, `dev_viewer_package`, `dev_viewer_install`, `dev_viewer_activate` | Existing `dev viewer <verb>` | Keep viewer actions in the embedded developer framework. |
| `dev_task_status`, `dev_task_cancel` and the optional `async` mode on supported developer actions | MCP process scope | `streamfind-mcp.cpp` owns an in-memory task map and cancellation flags. Keep task IDs usable in their originating process. Record this surface exception explicitly. A cross-process task store would be a separate feature. |

Also inventory the exposed **operation** tools. The current aggregate catalogue includes `streamfind.inputs.select_paths`, `streamfind.inputs.read_csv`, `streamfind.outputs.write_table_csv`, `streamfind.outputs.write_json`, `streamfind.table_operations.bind_table_rows` and `streamfind.table_operations.bind_table_columns`. MCP also accepts registered operation IDs through `operations_.find(name)`. Record *listed*, *callable by ID* and *available through run_operation* separately. Generate operation bindings from the loaded catalogue. Keep existing direct calls working, including their flattened parameter form, and map them to the same execution logic as `operation run`. Preserve plugin visibility when the enabled plugin set changes.

**Follow-up decision (2026-11-30):** individual MCP tools for plugin operations were removed after review. Keep the six operation IDs as catalogue entries, but do not advertise or dispatch them as standalone MCP tools. Agents discover IDs with `get_operations`, inspect a selected schema with `get_operation`, then invoke it through the single generic `run_operation` tool. This supersedes the earlier direct-call acceptance requirement above; it avoids a plugin-dependent MCP tool list and duplicate dispatch while preserving operation discovery and execution.

The CLI also owns `service start|list|status|stop|restart|tray` and the `dev` dispatcher. Keep service lifecycle commands locally available even before a service or catalogue is available. MCP startup may still invoke `service start`. Preserve package-scoped discovery, the explicit `STREAMFIND_SERVICE_ENDPOINT` override, and continued service operation after a client exits.

## Contract ownership and execution path

1. **Author the public contract in the owning semantic resources.** Extend the vocabulary and catalogue projection for CLI tokens, option-to-argument bindings, surface availability and scope. Reuse existing semantic IDs, parameter/field/result resources, guidance, constraints and examples. Add missing structured constraints such as mutually exclusive trigger variants to the projection. A required revision has no implicit CLI fallback. Put package-specific developer behavior in its owning framework.
2. **Build the runtime registry from the generated descriptors.** Trace the projection through `cpp/sdk/src/catalogue_builder.cpp`, `cpp/cmake/streamfind_semantic_catalogue.cmake` and the core catalogue reader. C++ binds a descriptor ID to an implementation and supplies runtime dependencies. Check for duplicate IDs, MCP names, CLI token sequences, unresolved references, missing handlers and ambiguous option mappings. Derive discovery, help and lookup from the same resolved entries. Keep protocol or process availability explicit.
3. **Execute once.** The adapters resolve a name or token sequence, decode values into one canonical JSON argument object, and pass it with invocation context to the bound handler. The context provides package configuration, project attachment and developer callbacks where relevant. Extract existing command behavior into this path, including any sequence of service calls and result assembly. Use `service_runtime_client.cpp` for service-owned actions. Review `api.cpp` before reusing a similarly named function because synchronous behavior and return envelopes can differ.
4. **Format at the adapter boundary.** Preserve MCP initialization, notifications, request IDs, tool annotations, textual versus structured content, bounded responses and the distinction between JSON-RPC errors and tool errors. Preserve the absence of MCP outputSchema where the current result cannot satisfy it. The CLI translates flags and JSON files, writes the machine-readable result to stdout, and sends diagnostic text to stderr with the appropriate exit code. Keep current CLI output and exit behavior for existing routes. Define a JSON file option for nested objects on new routes. Reject conflicting input forms and preserve UTF-8 paths, spaces, nulls, arrays and integer types.
5. **Keep validation at its owner.** The common command layer validates decoded public arguments. The service remains authoritative for state-dependent decisions such as a stale revision or a busy workflow. Surface the original error and its category. Avoid automatic resubmission of mutations on conflict or after an uncertain response.

### First implementation slice: scheduler settings

Use the three existing scheduler commands to prove the design end to end. Both interfaces already exist, and a stale edit provides an observable failure case.

| Canonical input to `set_scheduler_settings` | CLI binding | MCP binding |
| --- | --- | --- |
| `project_path` (string) | `--project-path` | JSON string |
| `configuration_revision` (integer) | `--revision` | JSON integer from the preceding get |
| `scheduler_settings` (object) | Parse the UTF-8 object in `--settings-file` | JSON object directly |

For example, with a disposable project, read the revision with `streamfind scheduler get --project-path example.sf`. Put `{"enabled":false,"execution_mode":"detailed","trigger":{"type":"interval","seconds":300}}` in `settings.json`. Run `streamfind scheduler set --project-path example.sf --revision <returned-revision> --settings-file settings.json`. The shared setter adapts these three inputs to the existing project configuration service call. Both callers receive `{scheduler_settings, configuration_revision}`. Read back through MCP, change the settings there, then submit the old revision through the CLI. Verify the conflict and read back the winning edit. Cover the reverse direction, both trigger variants, optional retries, and status history pagination.

## Contract audit before implementation

The packaged Windows MCP server listed 61 tools. The two probes below used stdio discovery and read-only calls. The remaining findings come from tracing the checked-out handlers to their service endpoints. Use disposable projects for the state-changing acceptance cases.

| Confirmed in the package | Required correction and acceptance check |
| --- | --- |
| All six direct operation schemas listed above omit the required project scope. For example, `{}` satisfies the published `streamfind.table_operations.bind_table_rows` schema, but the handler returns `Plugin operations require project_path`. | Compose the required `project_path` and optional `operation_instance` and `inputs` with each operation's flattened parameter schema. Check for name collisions during projection. Exercise a direct call and the equivalent `run_operation` call against the same saved node. See `cpp/core/src/catalogue.cpp` and `cpp/core/src/mcp.cpp`. |
| `get_dependencies` advertises an optional `operation`. Calling it with an unregistered operation returned the same payload as calling it with no arguments. The handler invokes the provider without an operation and HTTP exposes a global list. | Describe the global result in both interfaces. Record current acceptance of the unused argument before changing discovery or validation. Adding actual filtering would require a separate behavior change. |

| Source-traced difference | Implementation and regression guidance |
| --- | --- |
| **CLI service selection.** The baseline accepted `service stop --port P` and silently ignored the port. | Resolved: the CLI rejects `--port` except for `service start`, validates the entire port token, and fails before service discovery. The packaged invalid invocation returned exit code 1 with the expected diagnostic. |
| **Workflow execution mode.** The baseline native facade omitted the selected mode. | Resolved: `run_workflow` forwards `execution_mode` through the shared API to the service. CLI and MCP now reach that same handler; MCP applies only its protocol result wrapper. |
| **Scheduler input.** The baseline accepted partial numeric tokens and had weak type checks. | Resolved: CLI integer parsing consumes the full token and rejects negative/overflow values; the shared scheduler command validates JSON integer types and ranges before attaching to the project. Settings-file parsing precedes dispatch. Scheduler configuration contracts and packaged cross-interface tests pass. |
| **Revision conflicts.** HTTP 409 carried a code and expected/current revisions, but the runtime client discarded them. | Resolved: `ServiceHttpError` retains the status and body. MCP returns `structuredContent` while keeping `isError`; CLI writes the JSON diagnostic to stderr and retains a nonzero exit. A real stale scheduler update verified both surfaces. |
| **Validation and result semantics.** The baseline conflated saved-graph and candidate-graph validation; execution snapshots and workflow metadata have distinct native/MCP projections. | Resolved: semantic guidance distinguishes saved workflow validation from candidate graph validation. The API handler owns the canonical results; CLI JSON output and MCP text/structured result formatting remain explicit adapter boundaries. Contract tests validate semantic result schemas and MCP projection. |
| **Result paging and discovery guidance.** The baseline clamped out-of-range `request_result` paging values and named an unavailable project-configuration tool in general guidance. | Resolved: semantic guidance documents the clamp and exact output-port/instance behavior; MCP instructions refer to the available scheduler settings tools. The contract enforces semantic coverage and rejects descriptions that diverge from the catalogue. |

The scheduler settings payload already agrees across CLI, MCP and HTTP. Its public fields are `scheduler_settings` and `configuration_revision`. The runtime client and service translate these to the internal versioned project configuration. Keep that mapping internal. In every migration batch, separate description fixes and forwarding fixes from changes to previously accepted input, and record any proposed service behavior change for separate review.

## Operation tool simplification

MCP `tools/list` now contains API commands only. Plugin operations remain discoverable through `get_plugins`, `get_operations`, and `get_operation`; standalone execution uses `run_operation` with `operation`, `project_path`, an `arguments` object matching the selected operation schema, and optional `inputs`/`operation_instance`. Direct calls by operation ID are rejected as unknown MCP tools. The CLI already follows this generic execution shape through `streamfind operation run`.

Verification after this simplification: `sfdev package` refreshed `tmp/packaged_build`; all 56/56 CTest checks passed. The packaged MCP executable listed 55 tools, listed zero operation IDs as tools, retained `run_operation`, returned the `streamfind.inputs.select_paths` definition through `get_operation`, and rejected a direct `streamfind.inputs.select_paths` tool call as unknown. The smoke check used the executable under this checkout's package and set an unreachable service endpoint so it would not start or attach to another service.

## Implementation sequence and acceptance

1. **Capture the baseline before moving dispatch.** Compare the packaged MCP listing and actual call paths with generated catalogue entries, CLI help and embedded dev routes. Use `tmp/projects/` for fixtures. Record a compatibility matrix keyed by ID, ownership, visibility, caller scope, existing and target syntax, canonical input/output and observed failure. Include calls accepted without advertising, and the three filtered commands above. Capture representative success and error envelopes for later comparison. Record setup-dependent fields separately from assertions.
2. **Build the projection and migrate the scheduler slice.** Add catalogue projection checks and bind only the scheduler family first. In one change, switch both adapters for that family and remove their duplicated schema, help fragments and handlers. Demonstrate that the old CLI spelling and existing MCP tool names exercise the new path. The rest of the command families continue through their existing owners until their respective change.
3. **Move the remaining command families in reviewable batches.** Start with catalogue queries and read-only project commands. Follow with project lifecycle and workflow edits, execution and results, then dependency and developer adapters. For each batch capture the baseline, bind the handler, switch both adapters, remove the superseded dispatch and run the family checks before proceeding. For developer actions reuse the existing argument-vector invocation of the bundled `streamfind-dev` process. CLI and MCP should consume the same argument mapping. Preserve MCP task ownership.
4. **Resolve parity across the complete package.** Compare expected and actual names in both directions for each surface. Exercise representative calls over real packaged stdio and CLI processes against the same service, and use isolated equivalent fixtures for mutating comparisons. Compare stable result fields, persisted effects and failure categories. Check that an invalid call cannot make a second mutation. Include an unknown command, missing inputs, a Unicode project path, invalid nested settings, workflow revision conflicts, async run acceptance, operation-instance ambiguity and bounded Arrow result queries. Use fixtures for installation and developer cancellation.
5. **Make registry ownership a contributor rule.** Update `AGENTS.md`, the CLI guide and MCP quickstart when the registry lands. Each new public command must include its descriptor, one bound handler, both adapter mappings (or a documented scope exception), a successful example and a failure case. Require projection and adapter parity tests in the existing native test workflow. Render CLI help and MCP descriptions from the descriptor. Adding an operation to a plugin should require only the plugin operation contract and implementation.

## Verification and handoff

- Extend the existing `cpp/core/tests/unit/mcp_schema_contract.cpp` and relevant service/operation contracts. Register new C++ registry and CLI contracts with CTest under `cpp/core/tests/`. Keep package-level scripts and disposable fixtures under their repository-owned development locations.
- Use `sfdev env show` and `sfdev doctor --workflow native`. Rebuild `streamfind_aggregate_catalogue` after semantic changes. Build the CLI, MCP and test targets before running focused checks with `sfdev test backend --filter <regex>`. Require catalogue conformance, baseline compatibility and the new parity checks for every migrated batch.
- Run the full native suite and refresh the package with `sfdev package` on Windows. Smoke-test the packaged CLI/MCP mappings, app asset serving, a workflow HTTP action and its WebSocket event stream. Confirm both clients refer to the same service instance and project. Use this checkout's package and port 8787 in the primary checkout or the assigned isolated port in a worktree. Repeat CLI argument/file and MCP stdio checks in the Linux package during Linux verification.
- Before archiving in `.plans/completed/`, record the delivered routes, verified scope exceptions, catalogue and CTest outcomes, package paths/platforms, and any outstanding decision. Completion requires every inventoried command to have its implemented mappings or a documented exception and every existing service behavior covered by the baseline to pass.
