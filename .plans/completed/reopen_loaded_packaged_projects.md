# Reopen the loaded packaged projects

Status: completed
Created: 2026-12-06

## Goal

In the next development session, use this checkout's `tmp/packaged_build` service and CLI to make all five currently loaded demo projects available again. Preserve each project's current workflow definition and published results. Do not rerun workflows unless separately requested.

## Current service snapshot

Captured on 2026-12-06 from the running packaged service at `http://127.0.0.1:8787`. The service was healthy, its executable was `tmp/packaged_build/bin/streamfind-server.exe`, and it reported five open project handles, zero active workers, and zero active workflows. All five result stores reported `ready`, with zero invalid results and zero staging runs.

The service instance and session IDs are runtime-generated and may change. In the next session, rediscover the service and match projects by canonical project path, not by saved session ID. The CLI's `service status --json` currently reports project entries as empty objects; use the authenticated `/session` endpoint described below to inspect the live paths.

| Project | Project path | Published results at snapshot |
| --- | --- | ---: |
| NTA wastewater | `C:\Users\apoli\Documents\GitHub\streamfind\tmp\projects\dev-nta-wastewater.sf` | 47 |
| Impurities, ACC1 27166 4 | `C:\Users\apoli\Documents\GitHub\streamfind\tmp\projects\dev-impurities-acc1-27166.sf` | 52 |
| OPC UA pH meter | `C:\Users\apoli\Documents\GitHub\streamfind\tmp\projects\dev-opcua-ph-meter.sf` | 13 |
| MRM quantification with internal standards | `C:\Users\apoli\Documents\GitHub\streamfind\tmp\projects\dev-mrm-quantification-with-internal-standards.sf` | 14 |
| MRM quantification without internal standards | `C:\Users\apoli\Documents\GitHub\streamfind\tmp\projects\dev-mrm-quantification-without-internal-standards.sf` | 14 |

## Procedure for the next session

Run from the repository root in PowerShell 7. Use the packaged CLI only:

```powershell
$cli = (Resolve-Path 'tmp/packaged_build/bin/streamfind.exe').Path
$expectedServer = (Resolve-Path 'tmp/packaged_build/bin/streamfind-server.exe').Path
$serviceList = @(& $cli service status --json | ConvertFrom-Json)
```

1. If no service is returned, start the packaged service on port 8787 and query status again:

   ```powershell
   & $cli service start --port 8787
   $serviceList = @(& $cli service status --json | ConvertFrom-Json)
   ```

2. Select the service whose `executable` resolves to `$expectedServer`. Confirm it is healthy and its endpoint is the intended package service. Do not attach to a service from another checkout or package. If multiple package-scoped services are reported, select by executable and instance explicitly.

3. Read its current project handles. The service record path is included in status output; read the token from that local record without printing it, then request `/session`:

   ```powershell
   $service = $serviceList | Where-Object {
       [IO.Path]::GetFullPath($_.executable) -eq [IO.Path]::GetFullPath($expectedServer)
   } | Select-Object -First 1
   if (-not $service) { throw 'The packaged service was not found.' }
   $record = Get-Content -Raw -LiteralPath $service.record_path | ConvertFrom-Json
   $headers = @{ 'X-streamfind-Token' = $record.token }
   $session = Invoke-RestMethod -Uri "$($service.endpoint)/session" -Headers $headers
   $openPaths = @($session.projects | ForEach-Object {
       [IO.Path]::GetFullPath($_.project_path)
   })
   ```

4. For each path in the table above, first verify the `.sf` folder and its `project.duckdb` exist. If the canonical path is already present in `$openPaths`, leave that handle in place. Otherwise open it with the packaged CLI:

   ```powershell
   & $cli project open --project-path '<project path from the table>'
   ```

   `project open` opens a service-side handle and returns a project description. Do not close the handle at the end of the CLI invocation. Avoid opening a duplicate path; the service will reject a database that is already attached to another handle.

5. Request `/session` again and verify all five canonical paths are present exactly once. Confirm each project has an empty `diagnostics` array, a `ready` result store, and the expected published-result count when it has not changed since this snapshot. Record changed counts without treating them as failures.

6. If needed, inspect a workflow's current run status without changing it:

   ```powershell
   & $cli workflow execution get --project-path '<project path from the table>'
   ```

   The five workflows had completed at the time of this snapshot. Loading projects is only a session-open task: do not call `workflow run`, clear results, or force-recreate a project.

## Current workflow configuration notes

- NTA node 13 (`mass_spec.nta.read_csv_suspect_targets`) is configured to read `C:\Users\apoli\.streamfind\streamfind.data\data\mass_spec\wastewater\internal_standards_ms2.csv`, which includes MS2 data. Its latest run completed 22/22 operations.
- The impurities project uses files under `D:\example_files\ms_merck\More Data OLED Routine for Ricardo`; its latest run completed 19/19 operations after MetFrag Fragmenter 0.3.0 was installed in the user's `.streamfind` tools.
- OPC UA pH and both MRM quantification projects completed their prior workflow runs. Their latest published result counts are recorded in the table.

## Completion record

The project inventory and result-store state above were read from the live service on 2026-12-06. In the next session, append a dated note here with the service executable/endpoint, any paths opened, and final verification counts. Keep generated logs under `tmp/logs/`.

### 2026-12-07 execution

Started the package-scoped service from `tmp/packaged_build/bin/streamfind.exe` at `http://127.0.0.1:8787` (service instance `service-9ade4a763749949b35fefde0`; server executable `tmp/packaged_build/bin/streamfind-server.exe`). Opened all five project folders listed above through `streamfind project open`. Re-read the authenticated `/session` inventory and verified exactly one handle per project. All result stores were `ready`, had zero diagnostics, and retained the snapshot counts: NTA 47, impurities 52, OPC UA pH 13, MRM with internal standards 14, MRM without internal standards 14. No workflow was rerun and no results were cleared.

### 2026-12-07 repeat execution

Started/reused the packaged service at `http://127.0.0.1:8787` (service instance `service-423b509087450294acbf593b`, executable `tmp/packaged_build/bin/streamfind-server.exe`) and opened the five planned projects through the packaged CLI. Verified one handle each in `/session`; all result stores were `ready`, had zero diagnostics, and retained the counts 47, 52, 13, 14, and 14 in table order. No workflow was rerun and no results were cleared.
