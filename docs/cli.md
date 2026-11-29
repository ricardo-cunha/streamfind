# Command-line interfaces

Each native release contains four related executable surfaces. They share the
same package-relative configuration and service-discovery scope:

| Executable | Role | Communication |
| --- | --- | --- |
| `streamfind` | Public service and package CLI | Terminal commands |
| `streamfind-app` | Opens the packaged browser application | Local browser plus shared service |
| `streamfind-mcp` | MCP adapter for applications and AI agents | JSON-RPC over stdio |
| `streamfind-dev` | Development commands for external plugins and viewers | Terminal commands |

The `streamfind` CLI, app launcher, and MCP adapter use the same package-local
service. Starting one does not create a second project runtime. Keep the
package directory intact so executables can resolve `app/`, `core/`, `plugins/`,
`viewers/`, and their native libraries.

## Public CLI

Run the CLI from the extracted package directory:

```powershell
.\bin\streamfind.exe service start
.\bin\streamfind.exe service status
.\bin\streamfind.exe service list
.\bin\streamfind.exe service stop
```

On Linux, use the equivalent paths:

```sh
./bin/streamfind service start
./bin/streamfind service status
./bin/streamfind service list
./bin/streamfind service stop
```

The preferred service port is configured in `bin/streamfind.json`. Use
`service start --port <port>` to require a specific port; use a different port
for each package or worktree tested at the same time. `service status --json`
is useful for scripts and diagnostics. The service owns project sessions,
workflow execution, result publication, and the worker processes.

The service is package-scoped by the executable directory. Use
`STREAMFIND_RUNTIME_DIR` only when deliberately selecting a shared discovery
scope. Use `STREAMFIND_SERVICE_ENDPOINT` when an MCP process must attach to a
service in another scope.

### Scheduler settings

The public CLI can read and replace the scheduler settings for a project that
the running service can access. `scheduler get` returns the settings and their
`configuration_revision`. `scheduler status` returns runtime state, recent
trigger occurrences, and a page of newest-first run history. For an update, save the complete `scheduler_settings`
object from that response as JSON, edit it, and pass the same revision to
`scheduler set`:

```powershell
.\bin\streamfind.exe scheduler get --project-path C:\data\analysis.sf
.\bin\streamfind.exe scheduler status --project-path C:\data\analysis.sf --history-limit 50
.\bin\streamfind.exe scheduler set --project-path C:\data\analysis.sf `
  --settings-file C:\data\scheduler-settings.json --revision 1
```

```sh
./bin/streamfind scheduler get --project-path /data/analysis.sf
./bin/streamfind scheduler status --project-path /data/analysis.sf --history-limit 50
./bin/streamfind scheduler set --project-path /data/analysis.sf \
  --settings-file /data/scheduler-settings.json --revision 1
```

Run `streamfind scheduler --help` for the compact field summary. `scheduler status`
accepts `--history-limit` from 1 to 1000 (default 100) and a zero-based
`--history-offset` (default 0); increase the offset by the page size to read
older history. The same read-only state is available through MCP as
`get_scheduler_state` with `history_limit` and `history_offset`. Use the
`configuration_revision` returned by `scheduler get`; a stale revision returns
a conflict instead of overwriting another client's change.

The settings file contains the canonical `scheduler_settings` object only. The
app, CLI, and MCP use the same fields and validation rules. Do not put the
`scheduler_settings` response envelope, `configuration_revision`,
`configuration_schema_version`, a `schedules` array, or workflow/schedule IDs
in the file. The required fields are `enabled`, `execution_mode`, and
`trigger`; `retry_policy` is optional. For example:

```json
{
  "enabled": true,
  "execution_mode": "detailed",
  "trigger": { "type": "interval", "seconds": 300 },
  "retry_policy": { "max_retries": 3, "retry_delay_seconds": 30 }
}
```

`retry_policy` is optional for either trigger. `max_retries` is the number of
additional attempts after a failed scheduled run, and `retry_delay_seconds` is
the wait before each retry. Workflow and schedule IDs are managed internally.
`interval` requires a positive integer `seconds`; its first run is due after
that period. `after_completion` requires a nonnegative integer `delay_seconds`;
its first run is due immediately, then it repeats after a successful run plus
the delay. If retry attempts are exhausted, `after_completion` is suspended;
interval scheduling continues with later intervals and receives a fresh retry
budget. Cancelled or interrupted runs are not retried and suspend scheduling;
save the settings again to reactivate it. Runs never overlap, and missed
intervals coalesce into one run after the active run finishes.
A stale revision is rejected; run
`scheduler get` again and reconcile the edit before retrying. The MCP adapter
offers the same operation as `get_scheduler_settings` and
`set_scheduler_settings`.

Settings can be saved while a scheduled occurrence is running. That occurrence
and any retries it earns keep the scheduler definition they started with; the
saved replacement is applied when that occurrence reaches a final outcome.
Disabling scheduling takes effect for future admissions, while the active run
is allowed to finish. Cancelling or interrupting a run suspends recurrence.

## Browser app

Start the app launcher from the same package:

```powershell
.\bin\streamfind-app.exe
```

```sh
./bin/streamfind-app
```

The launcher asks the public CLI to start or reuse the package service and
opens the packaged `app/index.html` in the default browser. Closing the browser
does not stop the service. Stop it explicitly with `streamfind service stop` or
the Linux equivalent.

## MCP adapter

Configure an MCP client to launch the package executable directly:

```text
Windows: <package>\bin\streamfind-mcp.exe
Linux:   <package>/bin/streamfind-mcp
```

The adapter communicates over stdin/stdout using JSON-RPC. It attaches to or
starts the same package-scoped service used by the app and CLI. It does not
stop that service when the MCP client disconnects. See the [MCP quickstart](quickstart/cpp-mcp.md)
for initialization, discovery, project, workflow, and result requests.

## Embedded development CLI

`streamfind-dev` is included in the same release archive. It is the embedded
development framework for plugin and viewer work outside the streamfind
checkout; it is not a second runtime package or a separate release artifact.

Inspect the available commands from the extracted package:

```powershell
.\bin\streamfind-dev.exe --help
.\bin\streamfind-dev.exe doctor --json
```

The corresponding Linux executable is `./bin/streamfind-dev`. Typical native
plugin commands are:

```text
streamfind-dev plugin create <name> --workspace <workspace>
streamfind-dev plugin build --plugin <workspace> --sdk <package>
streamfind-dev plugin test --plugin <workspace> --sdk <package>
streamfind-dev plugin validate --plugin <workspace> --sdk <package>
streamfind-dev plugin package --plugin <workspace> --sdk <package>
streamfind-dev plugin install --package <package>
streamfind-dev plugin activate <plugin-id> --version <version>
```

Viewer development uses the corresponding `viewer create|build|test|validate|package|install|activate`
commands. Installed packages are kept in the user-managed extension store
under `$STREAMFIND_HOME/extensions/plugins/` and
`$STREAMFIND_HOME/extensions/viewers/`; they are selected by the package's
`enabled_plugins` and `enabled_viewers` settings.

For checkout development of streamfind itself, use [`sfdev`](../scripts/README.md)
from the repository. `sfdev` owns repository builds, tests, packaging, and
release orchestration; `streamfind-dev` owns development performed from an
extracted package.
