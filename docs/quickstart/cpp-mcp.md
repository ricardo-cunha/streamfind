# Use the C++ MCP server

For the roles of the public CLI, browser launcher, MCP adapter, and embedded
development CLI, see [Command-line interfaces](../cli.md).

The C++ MCP server is included in the
[Windows x64 and Linux x86_64 C++ packages](../releases.md). It communicates
with MCP clients using JSON-RPC messages over standard input/output.

## Start the server

After extracting a release package, configure your MCP client to launch:

```text
Windows: <package>\bin\streamfind-mcp.exe
Linux:   <package>/bin/streamfind-mcp
```

Keep the extracted package layout intact. The catalogue and native libraries
are required runtime data for the server.

Starting `streamfind-mcp` does not start the service. Call the `ensure_service`
MCP tool when you need service-backed functionality. It reuses a healthy service
in the package scope, or starts one through the package's `streamfind service
start` command and waits for it to become healthy. On Windows the tray manager
appears in the notification area; on Linux it runs headlessly. The MCP process
does not stop the service when the MCP client exits. The app launcher uses the
same manager, so app and MCP sessions see the same open projects and workflow
runs. Catalogue discovery tools work while the service is stopped. Close the
tray manager or run `streamfind service stop` to stop the service; closing the
browser alone leaves it running.

The package also contains one `streamfind.json` beside the service binaries.
It controls the enabled plugins and the preferred local service port:

```json
{
  "server": {"port": 8787, "automatic_port_fallback": true},
  "plugin_roots": {"development": [], "deployment": ["../plugins"]},
  "viewer_roots": {"development": [], "deployment": ["../viewers/native"]},
  "enabled_plugins": ["native.plugin.mass_spec", "native.plugin.raman", "native.plugin.sensors", "native.plugin.statistics"],
  "enabled_viewers": []
}
```

The CLI, app host, tray, and MCP runtime use this same configuration. Each
installation or build automatically gets a service-discovery scope derived from
the executable directory. Its CLI, app, tray, server, and MCP share that scope;
another checkout/package cannot accidentally attach to or stop its service.
The service publishes its actual endpoint in that scope, so app and MCP use the
same port even when automatic fallback was needed.

If the preferred port is busy, automatic fallback selects an available port
from the next 128 ports. Set `automatic_port_fallback` to `false` to require the
configured port. `streamfind service start --port <port>` is an explicit
override and fails if that exact port is unavailable. Ports are still shared
machine-wide, so use a distinct port for each simultaneously running package or
worktree. Set `STREAMFIND_RUNTIME_DIR` to intentionally share a custom discovery
scope. To connect an MCP process to a service in another scope, set
`STREAMFIND_SERVICE_ENDPOINT`; `ensure_service` checks that endpoint and never
starts a local service. Keep the service bound to loopback unless remote access
is deliberately configured and secured.

## Create and run a project

A typical client or AI agent uses this sequence:

1. call `initialize`;
2. call `tools/list` to discover the stable API command set;
3. call `create` with `project_path` naming a new `.sf` folder;
4. call `describe` to inspect the deterministic project descriptor, and
   `get_project_plugins` to list plugins represented in it;
5. call `get_plugins` to discover available operation plugins, then use
   `get_operations` and `get_operation` to find an operation ID and inspect its
   parameter schema.

Example requests, one JSON object per line:

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"create","arguments":{"project_path":"demo.sf"}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"get_plugins","arguments":{}}}
{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"get_operations","arguments":{"plugin":"mass_spec"}}}
{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"get_operation","arguments":{"operation":"streamfind.inputs.select_paths"}}}
{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"run_operation","arguments":{"operation":"streamfind.inputs.select_paths","project_path":"demo.sf","arguments":{"paths":["/data/run1.mzML"]}}}}
```

Include `project_path` on every applicable request. Operation-specific
parameters and constraints are returned by `get_operation`, not by separate
per-operation MCP tools.
Send the `notifications/initialized` notification after initialization; because
it is a notification, the server correctly sends no response.

`get_plugins` lists plugins that expose operations in the enabled catalogue.
`get_project_plugins` instead reports plugins represented by operation nodes in
the selected project's workflow; it is normally empty immediately after
`create` and fills as plugin operations are added.

## Build a workflow

Use a persisted operation graph for every multi-step workflow:

1. call `get_operations` to discover operations in a plugin;
2. call `get_operation` to inspect parameters and typed ports;
3. call `add_operation` with the canonical operation ID and a JSON
   `parameters` object; the service assigns the node's unique integer ID;
4. call `connect_operations` for each output-to-input dependency;
5. call `validate_workflow`;
6. call `get_workflow` and keep `metadata.definition_revision` when replacing
   the full graph with `set_workflow`; stale revisions are rejected so app and MCP
   edits cannot silently overwrite one another;
7. call `run_workflow`, optionally setting `execution_mode` to `detailed` or
   `pipeline` (default `detailed`);
8. poll `get_workflow_execution` until it reports a terminal state, then call
   `get_current_result_inventory` for current outputs or `get_result_inventory`
   for historical outputs.

To read a table, copy its `result_id` and choose column names from its
descriptor. For a table with a `compound` column, a filtered `request_result`
call can use these arguments.

```json
{
  "project_path": "<project.sf>",
  "result_id": "<result_id>",
  "include_data": true,
  "columns": ["compound"],
  "filters": [{"column": "compound", "operator": "eq", "value": "metoprolol"}],
  "limit": 5
}
```

Read `structuredContent.results[0].data` as an array of rows. If the client
only exposes text, parse `content[0].text` once and use `results[0].data`.
When `has_more` is true, keep the same filters and columns and set the next
`offset` to `offset + returned_rows`. For a JSON artifact, omit `columns`
and read its native JSON value from the same `data` field.

The workflow is stored in the project database, so it can be reopened,
validated, rerun, and inspected by another client. Published result payloads
are stored under `data/` inside the project `.sf` folder and their registry is
managed by the service. Use the generic `run_operation` tool for an independent
operation call. Pass its canonical ID in `operation`, the project folder in
`project_path`, and operation-specific values in the `arguments` object using
the schema returned by `get_operation`. Pass typed input values in `inputs`
when they are not resolved from a unique saved workflow node. Use a persisted
graph when downstream steps depend on upstream results.

Workflow and `run_operation` submissions are asynchronous. Once accepted, the
service owns the run; use the returned run or operation instance identifier
with `get_workflow_execution` to inspect progress and terminal errors. Both
execution modes retain completed results: `detailed` publishes each result as
its node completes, while `pipeline` publishes retained results when the
workflow finishes.

`list_workflow_demos` reads demos from enabled plugins in the MCP package. Its
response contains `workflows` and `diagnostics`; inspect diagnostics if an
expected demo is missing or a package resource cannot be read.

The MCP server uses the same service runtime as the browser application. It
does not open the project DuckDB itself: the service serializes workflow and
configuration updates, supervises workers, and publishes validated results for
both clients.

## MCP client configuration

Configure an MCP client to launch `streamfind-mcp.exe` or `streamfind-mcp` from
the extracted package over stdio. The executable resolves its catalogue,
plugins, worker, and native runtime paths relative to its own package location;
the package layout must remain intact.

If the catalogue is stored separately, set `STREAMFIND_CATALOGUE` to the path
of `catalogue.duckdb`. Otherwise keep the packaged catalogue in place.
