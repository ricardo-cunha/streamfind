# streamfind Agent Instructions

## General Guidance

- Read and follow the applicable skill below before making changes in its area.
- Keep changes focused and preserve the existing architecture and package boundaries.
- Do not modify third-party or vendored source under `cpp/vendor/` unless explicitly requested.
- Run the narrowest relevant validation after each change and report concrete results.

### Shared CLI and MCP command contracts

- Public MCP tools and their command-level argument schemas are projected from
  the semantic catalogue. Do not add a tool name, description, input schema, or
  user-facing guidance only in the MCP adapter; define the command, parameters,
  constraints, examples, effects, and CLI syntax in the owning `semantic/`
  Turtle resources, then bind its implementation in the shared command layer.
- Before exposing a command through MCP or CLI, verify that its semantic
  resource projects to a named tool with a nonempty description and an input
  schema. Missing semantic fields are errors; do not replace them with an empty
  schema or an adapter-local fallback.
- CLI and MCP adapters must decode into the same canonical JSON argument names
  and call the same command handler. Keep genuinely process-local actions
  (service lifecycle and embedded developer task tracking) documented as scope
  exceptions in the command registry plan.
- Extend the semantic projection and the native MCP/CLI contract checks when a
  public command is added or changed. Verify advertised argument names against
  the request fields consumed by the handler.

## `sfdev` Checkout Development Framework

Use `sfdev` as the standard interface for repository setup, native and
frontend builds, supported tests, app startup, package creation, and releases.
The command implementation is `scripts/sfdev.ps1`; the detailed user and agent
guide is [`scripts/README.md`](scripts/README.md). Read that guide when a task
uses an unfamiliar workflow, and check `sfdev help <command>` before invoking
commands with effects you have not used in the current checkout.

- `sfdev` requires PowerShell 7 or later. Windows PowerShell 5.1 is not
  supported. In automation or when the shell alias is unavailable, invoke it
  with `pwsh -NoProfile -File scripts/sfdev.ps1 <arguments>` from the checkout
  root. Install PowerShell through the host platform's package manager; do not
  put it under `.streamfind/tools`. See [`scripts/README.md`](scripts/README.md)
  for the Windows WinGet command and official Linux install instructions.
  `sfdev env shell` defines a checkout-local alias for that shell only.
- At the start of development, inspect `sfdev env show` and run the relevant
  `sfdev doctor --workflow native|frontend|scripts`. Use
  `sfdev setup --components ...` to provision supported prerequisites; do not
  invent tool paths or use system Python for repository scripts.
- Use the narrowest supported command (`sfdev build backend --target ...`, a
  CTest filter, a frontend command, or a development script) that covers the
  change. `sfdev --dry-run` is not a global flag: use it only in the position
  shown by that command's help. Depending on the command, dry-run prints the
  planned process steps and environment or the cleanup targets. It does not
  execute those steps or deletions, and does not prove that a planned build,
  test, or service operation will succeed.
- Discover development checks with `sfdev script list`, inspect their
  invocation with `sfdev script info PATH`, and run them with
  `sfdev script run PATH -- ARGUMENTS`. Script IDs are relative to
  `scripts/dev/`; `--dry-run` belongs before the argument separator `--`.
  Python scripts run with the repository `.venv`.
- `sfdev workflows nta|impurities|quantification` creates a validated,
  editable workflow project through MCP in an already-running service. It
  writes projects under `tmp/projects/` and does not execute their operations.
  `--url` selects a service endpoint, `--project-name` selects the project
  basename, and `--force` deletes the existing DuckDB, sibling `.data` store,
  and workflow sidecar before replacement. Ensure the project is closed in the
  app first. Do not assume a dry run has created a project or started a service.
- Keep generated projects, logs, build trees, and packages in this checkout's
  `tmp/`. For worktrees, follow the isolated paths and port allocation in
  [Worktree sandbox testing](#worktree-sandbox-testing); never use another
  checkout's `tmp/` outputs or mistake its running app for this worktree.
- Use `sfdev clean` only when cleanup is part of the task. Preview destructive
  cleanup with `sfdev clean --scope ... --dry-run`; `all-temp` removes all
  contents of `tmp/`, including projects, logs, packages, and release archives.

For command examples, setup details, logging, dry-run output, package and
release flows, see [`scripts/README.md`](scripts/README.md). That guide and
`sfdev help` should stay aligned with the implementation.

### Checkout development versus embedded development

`sfdev` is the checkout development framework. It operates on the repository
source tree and owns repository setup, native/frontend builds, CTest, packaged
Windows verification, and platform release creation. It writes checkout-local
builds, logs, packages, and release archives under `tmp/`.

The release-bundled development framework is the separate `streamfind-dev`
dispatcher and provisioning content shipped inside a packaged build or
extracted release. It is used after a runtime package has been delivered, to
create and develop external plugins and viewers against that package's SDK.
The two tools have different entrypoints, inputs, and workspaces: `sfdev`
develops this repository checkout, while `streamfind-dev` develops external
projects against an installed release. `streamfind-dev` does not rebuild the
streamfind core or replace `sfdev`.

From Windows, Linux release creation is explicitly orchestrated by the
checkout framework with:

```powershell
sfdev release prepare --linux --distribution Ubuntu
sfdev release verify --linux --distribution Ubuntu
```

These commands mirror the current checkout into the selected WSL
distribution's native Linux home as `/home/<linux-user>/<worktree-name>`.
The Linux build, tests, package validation, and extracted MCP smoke run there;
only the verified Linux archive and combined checksums are exported to this
checkout's `tmp/release-output/`. `/mnt/c` is used only as the WSL bridge for
source synchronization and final artifact export, never as the Linux build
tree.

## C++ Project Rules

- On Windows, build and package the C++ core and native plugins with the MSYS2 MinGW-w64 UCRT64 GCC stack: GCC/G++, CMake, Ninja, and Arrow development packages. Prefer an existing system MSYS2 installation; if unavailable, provision MSYS2 and its packages under `%USERPROFILE%\.streamfind\tools\msys2` (or `%STREAMFIND_HOME%\tools\msys2`). Resolve the root through `STREAMFIND_MSYS2_ROOT`; do not hard-code a machine-specific MSYS2 path. Do not use MSVC, Visual Studio environment initialization, `cl.exe`, or the MSVC linker for streamfind core/plugin builds or release distributions. Package matching MinGW runtime DLLs under the runtime vendor tree when required.
- Do not create anonymous namespaces (`namespace {}`) in project C++ code.
- Use an explicit named internal namespace such as `streamfind::detail` for non-public helpers, or use a file-local `static` function where appropriate.
- This rule applies to `cpp/` and project-owned C++ code. Do not rewrite third-party or vendored source under `cpp/vendor/`.

## Test Ownership and Separation

- `cpp/core/tests/` and `cpp/plugins/*/tests/` contain the official native test
  suite only. Tests in these directories must be C++ unit or contract tests,
  must be registered with CTest, and must run through the supported CMake/Ninja
  build. Do not add Python, notebook, workflow, or ad-hoc DuckDB tests there.
- There is no repository-root `tests/` test suite. Do not recreate one for
  plugin or mass-spectrometry testing. Plugin-specific C++ tests belong under
  the owning plugin's `cpp/plugins/<domain>/tests/` directory.
- Python tests, data-backed parser checks, NTA/MassSpec integration runs, and
  disposable project validation are development checks. Keep them under
  `scripts/dev/` (normally `scripts/dev/cpp/`), invoke them with the repository
  `.venv`, and do not register them as official CTest tests. Demo workflow
  creation and execution are `sfdev workflows` command implementations under
  `scripts/workflows/`, not development scripts.
- Official native tests may use only small backend-neutral fixtures kept next to
  their owning C++ test area. Mass-spectrometry and other large example data
  must come from the shared `streamfind.data` checkout at
  `<user>/.streamfind/streamfind.data` (or `$STREAMFIND_HOME/streamfind.data`).
  Use `sfdev setup --components data` to provision it on demand. Development
  scripts resolve the same checkout so worktrees and external plugin projects
  use one data location. `STREAMFIND_EXAMPLE_DATA_ROOT` may explicitly point
  to a different data directory.
- Build and release validation may invoke CTest from `scripts/build/`. Checks
  against packaged or extracted assets belong under `scripts/test/`; release
  builders remain under `scripts/release/`.

## Local-only Rust development

The `rust/` source tree and `rust_scripts/` helper tree are intentionally
ignored and are not part of the tracked C++ project or any release artifact.
They may be used locally for experiments, but do not add Rust source, tests,
Cargo metadata, or Rust scripts to commits. The tracked build, test, release,
and documentation workflows are C++-only.
## Legacy-Free Development

During the active streamfind refactor, the codebase must move toward the target architecture without accumulating legacy scaffolding.

### Required Rules

- Do not create a legacy fallback, compatibility shim, forwarding module/package, duplicate source tree, dual execution path, transitional adapter, or migration helper.
- Do not preserve an old API or build path because the replacement is incomplete. Implement the replacement at its intended boundary.
- Treat relocations as atomic: after a move, there must be one owning implementation path.
- Do not add feature flags that select old versus new behaviour.
- Repairing an existing package or build break is allowed only when it preserves current behaviour without adding a new compatibility layer.

### When Compatibility Is Truly Required

For a released, user-facing transition that genuinely requires compatibility or data migration:

1. Stop the routine refactor.
2. Request an explicit, separately scoped decision.
3. Document the supported versions, removal date, and tests.
4. Isolate the transition code from the target implementation.
5. Remove it when the approved transition window ends.

Never introduce such code speculatively.

## Repository Python Environment

Use the repository-local `.venv` for every Python script, test, formatter, or package command in this repository. Use the same environment for dependency installation.

- Never run repository Python code with the system interpreter.
- Use `.venv\Scripts\python.exe` on Windows and `.venv/bin/python` on POSIX.
- Create `.venv` in the repository root from the pinned managed Python under
  `.streamfind/tools/python`; do not use a system Python installation or the
  Windows `py.exe` launcher.
- Provision the managed runtime and create or repair `.venv` with
  `sfdev setup --components python`.
- Install dependencies only into that environment.
- Prefer `python -m pip` through the selected interpreter.
- Verify the selected interpreter before running a script:
  - Windows: `.venv\Scripts\python.exe -c "import sys; print(sys.executable)"`
  - POSIX: `.venv/bin/python -c 'import sys; print(sys.executable)'`
- Do not use `python`, `python3`, or a system `pip` directly for repository work.

## User-Managed Development Tools

Install development tools under the current user's `.streamfind/tools`
directory. Python and Node.js are pinned and managed there for reproducible
repository tooling. Use managed Python only to create the checkout's `.venv`;
all repository Python scripts and packages stay in `.venv`. On Windows, default to
`%USERPROFILE%\.streamfind\tools`; on Linux/WSL, default to the Linux user's
`~/.streamfind/tools`. Respect `STREAMFIND_HOME` when it is set. Prefer a
compatible system tool already on `PATH` for tools that are not pinned by the
repository. Python and Node.js must use their pinned managed copies. Keep
repository package dependencies, such as
`frontend/node_modules`, in their project directory rather than copying them
into the user tool cache. Report the resolved tool path through `sfdev doctor`.

## Repository Scratch, Build, and Log Locations (`tmp/`)

All transient artifacts — scratch files, custom build trees, test outputs, temp
projects created during tests, logs, and any other disposable asset — belong in
the repository-local `tmp/` folder at the
checkout root (`<repo-root>/tmp/`). `tmp/` is gitignored
(`.gitignore` → `/tmp/`), removed by `scripts\clean\clean-repo-temp.cmd`, and
disposable by design: treat it as managed scratch, never as a place for
anything that must be committed.

- **Never** write repository-work temp files outside the repository (system
  `%TEMP%` / `TMP`, `AppData`, user home, `<tmp>`, `/tmp`, etc.).
- **Never** drop temp files, scratch, or ad-hoc build outputs in the
  repository root or in source directories (`cpp/`, `rust/`, `semantic/`,
  `docs/`, `tests/`, ...). Root-level `log/` and `cache/` are
  legacy locations that are being folded into `tmp/`; do not create new
  content there.

### Layout

- `scripts/setup/` — checkout tool and shared-data provisioning
- `scripts/build/` — configure, build, and package implementations
- `scripts/clean/` — cleanup implementations
- `scripts/workflows/` — demo-project creation and workflow-run implementations
- `scripts/release/` — release build and publishing implementations
- `scripts/test/` — tests and validation against built or packaged assets
- `scripts/plugin/` — external-plugin scaffolding commands
- `scripts/python-utils/` — documentation and repository Python utilities
- `scripts/shared/` — helpers shared by command implementations and checks
- `scripts/dev/` — tracked development-stage data/parser/NTA scripts only
- `tmp/build/` — custom/experimental build trees, ad-hoc binaries, staging areas
- `tmp/projects/` — DuckDB project files and fixtures created by tests or ad-hoc runs
- `tmp/logs/` — build, test, server, and session logs
- `tmp/scratch/` — anything else transient

### Rules

- Development-stage checks and their wrappers belong under the tracked
  `scripts/dev/` directory. `sfdev` command implementations belong in the
  matching command folder listed above. Do not create scripts in generated
  `tmp/` directories or the system temp directory.
- Test code and ad-hoc runs that create temporary DuckDB projects or fixtures
  must place them under `tmp/projects/` (or another `tmp/`-anchored
  directory), never in `std::filesystem::temp_directory_path()` / system temp.
- Logs of builds, tests, servers, interactive sessions, and agent runs go to
  `tmp/logs/` with one file per run (or a run-specific subdirectory).
- Custom build trees created outside the canonical build presets go to
  `tmp/build/`.
- Housekeeping before committing on `dev_refactoring`:
  `scripts\clean\clean-repo-temp.cmd` removes generated build/test output,
  all contents of `tmp/`, legacy `build/`, `log/`, and `cache/` directories,
  and repository-owned Python caches and bytecode. It recreates only the empty
  `tmp/` anchor. It never removes tracked source or scripts, `.venv`,
  `node_modules`, or vendored source. Run it from any working directory before
  regenerating builds and packages.

### Native build, packaged-build, and release separation

Keep the three native distribution stages separate:

- `tmp/build/` contains four deterministic CMake/Ninja trees:
  `windows/core`, `windows/devkit`, `linux/core`, and `linux/devkit`. Core and
  developer-kit configurations must never share a build tree. Release scripts
  reuse the matching platform/core or platform/devkit tree and write archives
  only to `tmp/release-output/`.
- `tmp/packaged_build/` is the unpacked package for manual testing on the
  development machine's native OS. On this Windows checkout, create or refresh
  the Windows package from native Windows PowerShell with:

  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\build\cpp\package-cpp.ps1
  ```

  Do not run this package workflow through WSL. WSL is reserved for Linux
  runtime and developer-kit release builds and their extracted-package tests;
  those workflows must not create or replace `tmp/packaged_build/`.

  For frontend-only changes, refresh the existing package without rebuilding
  native code with:

  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\build\cpp\update-packaged-frontend.ps1
  ```


  The script rebuilds `frontend/dist` and replaces only the package `app/`
  directory. If the package does not exist yet, create it with
  `package-cpp.ps1` first. The full package script also rebuilds the frontend
  automatically, so a clean package always contains the current UI.

  Use `-SkipTests` only when a test run has already been completed for the
  same build, and use `-CleanBuild` when changing toolchains or diagnosing a
  stale package. This directory is not archived, committed, tagged, or used
  as a GitHub release asset.
- `tmp/release-output/` contains versioned ZIP/TGZ archives and checksums
  produced only by the release scripts. A release build must use the
  canonical `VERSION`, run its required tests and package validation, and be
  published through the guarded release workflow described below.

The packaged build must be generated from the current frontend and native
sources in one run. Do not patch files inside `tmp/packaged_build/`; fix the
owning source or packaging rule and regenerate it. When validating the app,
run the executable from `tmp/packaged_build/bin/` so package-relative service,
plugin, catalogue, frontend, and runtime resolution is exercised. Keep
project databases and result-store sidecars used for testing under
`tmp/projects/` unless the test explicitly targets a user-provided project.

### Worktree sandbox testing

Treat every Git worktree as an isolated development and test sandbox. Use only
that worktree's source, build trees, package, release output, test projects,
result stores, and logs. Never point a worktree test at another checkout's
`tmp/` outputs, and never overwrite the main checkout's `tmp/packaged_build/`
or release files from a worktree.

- The packaged app is the only app verification target. Do not start a Vite
  development server or a build-tree service to inspect UI changes. Refresh
  frontend-only changes with `sfdev package --frontend-only`; use `sfdev
  package` for native, worker, packaging, or full app changes.
- Keep the primary packaged service port `8787` reserved. Allocate each
  simultaneously tested worktree a unique service port from `8791`–`8890`.
  Check that the port is free and not assigned to another active worktree
  before starting; never silently reuse another worktree's port.
- Build the package inside the target worktree, then start that package's CLI
  service with its assigned port. Verify the app at that endpoint and confirm
  the executable path belongs to the intended worktree/package.
- For a packaged build or extracted release package, use that package's CLI
  to start its tray-owned service, preserving the normal app/MCP lifecycle and
  package resource resolution:

  ```powershell
  bin\streamfind.exe service start --port <assigned-service-port>
  bin\streamfind.exe service status
  ```

  Then launch `bin\streamfind-app.exe` or that package's `bin\streamfind-mcp.exe`.
  Both attach to the same service scope and published endpoint. On Linux, use
  `bin/streamfind service start --port <assigned-service-port>` and
  `bin/streamfind-app` / `bin/streamfind-mcp`. Stop the service through the
  same package CLI when finished. Use the package built or extracted inside
  the current worktree's `tmp/`. Running `streamfind-server` directly is for
  server-specific development checks; it does not provide the tray-managed
  packaged lifecycle.
- Service discovery and tray-manager ownership are scoped automatically to
  the directory containing the running streamfind executables. The CLI, app,
  tray, server, and MCP from one build/package therefore share one registry;
  another checkout or package cannot discover, attach to, or stop that service
  through its default registry. Ports remain machine-wide TCP resources, so
  keep the allocated service ports unique. An explicit
  `STREAMFIND_RUNTIME_DIR` intentionally selects a shared/custom discovery
  scope. MCP can intentionally attach across scopes with
  `STREAMFIND_SERVICE_ENDPOINT`; when set, MCP does not auto-start its package's
  service.
- Keep any temporary project database and its sibling `.data` result store in
  the current worktree's `tmp/projects/`. Do not open a user's live project for
  routine worktree validation.
- Record test server output under the worktree's `tmp/logs/`. Stop only the
  server process started for that test (Ctrl+C for a foreground server), then
  verify that the assigned ports are released. Never stop a service merely
  because it is using one of the worktree test ports unless its executable path
  confirms it belongs to the current worktree and test.
- Before reporting a browser or release test as successful, verify the service
  endpoint and running executable path belong to the intended worktree/package.
  This prevents false results from a main-checkout service, stale package, or
  another worktree.

## Plan Management

- Keep at most one active Markdown plan directly under `.plans/`.
- Move completed plans to `.plans/completed/` and superseded, paused, or
  otherwise inactive plans to `.plans/stale/` before starting another plan.
- Keep completion notes and provenance in the relevant plan document. Do not
  create a separate `.plans/provenance/` folder.

## GitHub Releases

Release archives are not committed under a repository `releases/` directory.
The release builder writes temporary packages and checksums to
`tmp/release-output/`; the GitHub Release is the authoritative distribution
location.

When a version is ready:

1. Update the C++ `VERSION` file and any release notes.
2. Run `scripts/release/cpp/release-cpp.ps1 -Version <version>` (add `-Linux` when Linux
   packages are required). This builds, tests, packages, and hashes the
   archives under `tmp/release-output`.
3. Create and push the annotated tag to the official repository:

   ```powershell
   git tag -a v<version> -m "streamfind <version>"
   git push upstream dev_refactoring
   git push upstream v<version>
   ```

4. Publish the generated assets with the guarded helper:

   ```powershell
   scripts/release/publish-release.ps1 -Version <version>
   ```

   The helper requires authenticated `gh`, verifies every archive against
   `sha256sums.txt`, and refuses to overwrite an existing release by default.

To replace assets in an existing release intentionally, rebuild the same
version and pass the explicit replacement switch:

```powershell
scripts/release/publish-release.ps1 -Version <version> -Replace
```

This uses `gh release upload --clobber`. Do not move an already-published tag
for a materially different code revision; create a new version instead.

The current official repository is `ricardo-cunha/streamfind`. Use
`-Repository <owner>/<repo>` only when publishing to a deliberately different
repository. GitHub Release assets are separate from commits and do not update
automatically when `scripts/release/release.ps1` is run.

## Turtle Ontology Formatting

Use this style for every edit to `cpp/core/semantic/**/*.ttl` and
`cpp/plugins/*/semantic/**/*.ttl`.

### Syntax

- Keep the file as Turtle, not TriG. Do not add graph-wrapper braces around the document.
- Keep the existing `@prefix` declarations at the top of the file.
- Use the Turtle `a` shorthand for `rdf:type`; do not expand it to the full RDF type IRI.
- Use prefixed names such as `sf:Operation`, `sfcore:mass_spec`, and `skos:prefLabel` instead of full IRIs when a prefix exists.
- End declarations with `.` and use `;` for continued predicates.
- Use commas only for compact lists of objects with the same predicate.

### Layout

- Put one named resource per block.
- Indent predicates four spaces from the subject and continued objects eight spaces.
- Put long predicate lists on separate lines.
- Keep labels and definitions adjacent to the resource type.
- Keep `skos:inScheme sfcore:scheme` on catalogue concepts that belong to the shared scheme.
- Keep domain declarations in `cpp/plugins/<domain>/semantic/` and generic declarations in `cpp/core/semantic/`.
- Keep table columns and result properties explicit; do not hide schemas in comments or implementation code.

Example:

```turtle
sfcore:example
    a sf:Operation ;
    skos:inScheme sfcore:scheme ;
    sf:operationId "example" ;
    skos:prefLabel "Example operation" ;
    skos:definition "A concise description of the operation." ;
    sf:returns sfcore:exampleResult ;
    sf:mutatesProject false .
```

### Ontology Validation

Before validation, use the repository formatter when ontology formatting is
needed:

```powershell
& ".venv\Scripts\python.exe" scripts\python-utils\format_ttl.py
```

Run it from the repository root. The script formats every `*.ttl` file under
`cpp/core/semantic/` and `cpp/plugins/*/semantic/`; inspect the resulting diff and avoid using it when an
unrelated formatting-only rewrite would obscure the intended change.

After ontology edits, run from the repository root:

```powershell
cmake --build tmp\build\windows\core --target streamfind_aggregate_catalogue
```

The native SDK catalogue generator is the authoritative projection path. Python/Jena
validation is no longer part of the tracked runtime build layout.
