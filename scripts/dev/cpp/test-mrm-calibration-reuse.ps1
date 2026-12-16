[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$WiffPath,
    [string]$Endpoint = 'http://127.0.0.1:8791',
    [string]$ProjectPath
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).Path
. (Join-Path $root 'scripts/shared/mcp-common.ps1')
$raw = (Resolve-Path -LiteralPath $WiffPath).Path
if (-not (Test-Path -LiteralPath "$raw.scan" -PathType Leaf)) { throw "Missing WIFF companion: $raw.scan" }
$package = Join-Path $root 'tmp/packaged_build'
$projectDir = Join-Path $root 'tmp/projects'
New-Item -ItemType Directory -Force -Path $projectDir | Out-Null
$stamp = [Guid]::NewGuid().ToString('N').Substring(0, 10)
$bundle = Join-Path $projectDir "mrm-calibration-bundle-$stamp"
$workflowFile = Join-Path $root 'cpp/plugins/mass_spec/resources/workflows/mrm-calibration.json'

function New-Workflow {
    $workflow = Get-Content -LiteralPath $workflowFile -Raw | ConvertFrom-Json -AsHashtable
    $workflow.metadata.name = 'Mix1 MRM calibration reuse validation'
    $workflow.operations[0].parameters.source_paths = @($raw)
    $calibration = $workflow.operations | Where-Object operation -eq 'mass_spec.chromatograms.mrm_calibration' | Select-Object -First 1
    $quantification = $workflow.operations | Where-Object operation -eq 'mass_spec.chromatograms.mrm_quantification' | Select-Object -First 1
    $plan = $calibration.parameters
    $references = @($calibration.parameters.mrm_calibration_analyses_assignments)
    $samples = @($quantification.parameters.mrm_quantification_analyses_assignments)
    foreach ($row in $plan.mrm_quantification_method) {
        [void]$row.Remove('name')
        if ($row.target_id -eq 'diclofenac' -and $row.role -eq 'analyte') { $row.regression_model = 'wagner' }
        if ($row.target_id -eq 'sulfamethoxazol' -and $row.role -eq 'analyte') { $row.regression_model = 'linear' }
    }
    $references = @($references | Where-Object { $_.analysis -notmatch 'wasser|flush' })
    $samples = @($samples | Where-Object { $_.analysis -notmatch 'wasser|flush' })
    $workflow.operations = @($workflow.operations | Where-Object { $_.id -notin @(5, 6) })
    $workflow.connections = @($workflow.connections | Where-Object { $_.source_operation -notin @(5, 6) -and $_.target_operation -notin @(5, 6) })
    $workflow.operations += @(
        @{ id = 6; operation = 'mass_spec.chromatograms.mrm_calibration'; inputs = @{}; parameters = @{ mrm_quantification_method = $plan.mrm_quantification_method; mrm_calibration_analyses_assignments = $references; transition_tolerance_ppm = 30.0 }; position = @{ x = 1500; y = 350 } },
        @{ id = 7; operation = 'mass_spec.chromatograms.mrm_quantification'; inputs = @{}; parameters = @{ mrm_quantification_analyses_assignments = $samples }; position = @{ x = 2000; y = 350 } }
    )
    $workflow.connections += @(
        @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = 6; target_port = 'chromatogram_peaks_result' },
        @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = 7; target_port = 'chromatogram_peaks_result' },
        @{ source_operation = 6; source_port = 'mrm_quantification_method_result'; target_operation = 7; target_port = 'mrm_quantification_method_result' },
        @{ source_operation = 6; source_port = 'mrm_calibration_observations_result'; target_operation = 7; target_port = 'mrm_calibration_observations_result' },
        @{ source_operation = 6; source_port = 'mrm_calibration_models_result'; target_operation = 7; target_port = 'mrm_calibration_models_result' }
    )
    foreach ($branch in @(
        @{ filter = 8; calibration = 10; quantification = $null; assignments = $references; calibration_input = 6; y = 800 },
        @{ filter = 9; calibration = $null; quantification = 13; assignments = $samples; calibration_input = 10; y = 1250 }
    )) {
        $names = @($branch.assignments | ForEach-Object analysis | Sort-Object -Unique)
        $patterns = @($names | ForEach-Object { '^' + [regex]::Escape($_) + '$' })
        $workflow.operations += @{
            id = $branch.filter; operation = 'streamfind.table_operations.filter_table_regex'; inputs = @{}
            parameters = @{ column_name = 'analysis'; include_patterns = $patterns }
            position = @{ x = 1500; y = $branch.y }
        }
        $workflow.connections += @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = $branch.filter; target_port = 'table' }
        if ($null -ne $branch.calibration) {
            $workflow.operations += @{ id = $branch.calibration; operation = 'mass_spec.chromatograms.mrm_calibration'; inputs = @{}; parameters = @{ mrm_quantification_method = $plan.mrm_quantification_method; mrm_calibration_analyses_assignments = $references; transition_tolerance_ppm = 30.0 }; position = @{ x = 2000; y = $branch.y } }
            $workflow.connections += @(
                @{ source_operation = $branch.filter; source_port = 'table'; target_operation = $branch.calibration; target_port = 'chromatogram_peaks_result' }
            )
        }
        if ($null -ne $branch.quantification) {
            $workflow.operations += @{ id = $branch.quantification; operation = 'mass_spec.chromatograms.mrm_quantification'; inputs = @{}; parameters = @{ mrm_quantification_analyses_assignments = $samples }; position = @{ x = 2500; y = $branch.y } }
            $workflow.connections += @(
                @{ source_operation = $branch.filter; source_port = 'table'; target_operation = $branch.quantification; target_port = 'chromatogram_peaks_result' },
                @{ source_operation = $branch.calibration_input; source_port = 'mrm_calibration_observations_result'; target_operation = $branch.quantification; target_port = 'mrm_calibration_observations_result' },
                @{ source_operation = $branch.calibration_input; source_port = 'mrm_calibration_models_result'; target_operation = $branch.quantification; target_port = 'mrm_calibration_models_result' },
                @{ source_operation = $branch.calibration_input; source_port = 'mrm_quantification_method_result'; target_operation = $branch.quantification; target_port = 'mrm_quantification_method_result' }
            )
        }
    }
    $workflow.operations += @{ id = 14; operation = 'mass_spec.chromatograms.save_mrm_calibration'; inputs = @{};
        parameters = @{ calibration_directory = $bundle }; position = @{ x = 2000; y = 1650 } }
    foreach ($port in @('mrm_calibration_observations_result', 'mrm_calibration_models_result', 'mrm_quantification_method_result')) {
        $producer = 6
        $workflow.connections += @{ source_operation = $producer; source_port = $port; target_operation = 14; target_port = $port }
    }
    return $workflow
}

$script:toolId = 2
function Invoke-Tool([string]$Name, [hashtable]$Arguments) {
    $script:toolId++
    Invoke-McpTool $script:mcp $script:toolId $Name $Arguments
}

function Get-ResultRows([string]$Project, [int]$Producer, [string]$Port, [string[]]$Columns) {
    $inventory = @(Invoke-Tool 'get_result_inventory' @{ project_path = $Project })
    $candidate = @($inventory | Where-Object {
        [string]$_.producer_instance -eq [string]$Producer -and
        [string]$_.contract_id -eq $Port -and
        [string]$_.status -eq 'published'
    } | Sort-Object { [int]$_.workflow_revision } -Descending | Select-Object -First 1)
    if ($candidate.Count -ne 1) {
        throw "No unique published result for operation $Producer output $Port. Inventory=$($inventory | ConvertTo-Json -Depth 8 -Compress)"
    }
    $result = @(Invoke-Tool 'request_result' @{
        project_path = $Project; result_id = [string]$candidate[0].result_id
        include_data = $true; columns = $Columns; limit = 10000
    })
    if ($result.Count -ne 1 -or $result[0].has_more -or $null -eq $result[0].data) {
        throw "Expected one complete result for $Port, got $($result | ConvertTo-Json -Depth 8 -Compress)"
    }
    return @($result[0].data)
}

$script:runMeasurements = [System.Collections.Generic.List[object]]::new()

function Invoke-WorkflowRun([string]$project) {
    $sessions = (Invoke-RestMethod "$Endpoint/projects").projects
    $session = $sessions | Where-Object project_path -eq $project | Select-Object -First 1
    if (-not $session.session_id) { throw "No open service session for $project" }
    $eventsUrl = "$Endpoint/projects/$($session.session_id)/workflow/events"
    $previousEvents = Invoke-RestMethod "$eventsUrl`?limit=1"
    $lastEventId = [long]$previousEvents.latest_event_id
    Invoke-Tool 'run_workflow' @{ project_path = $project } | Out-Null
    $stateUrl = "$Endpoint/projects/$($session.session_id)/workflow/state"
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $readFailures = 0
    while ($clock.Elapsed.TotalMinutes -lt 10) {
        Start-Sleep -Seconds 1
        try {
            $state = Invoke-RestMethod $stateUrl -TimeoutSec 10
            $readFailures = 0
        } catch {
            $readFailures++
            if ($readFailures -ge 5) { throw }
            continue
        }
        if ($state.state -notin @('queued','running','cancelling')) {
            $clock.Stop()
            $errorText = ''
            if ($state.progress.PSObject.Properties.Name -contains 'error') {
                $errorText = [string]$state.progress.error
            }
            $runEvents = Invoke-RestMethod "$eventsUrl`?after=$lastEventId&limit=2000"
            $startedOperations = @{}
            $operationMetrics = [System.Collections.Generic.List[object]]::new()
            foreach ($event in $runEvents.events | Sort-Object event_id) {
                $operationId = if ($event.PSObject.Properties.Name -contains 'operation_id') {
                    [string]$event.operation_id
                } else { '' }
                if (-not $operationId) { continue }
                if ($event.type -eq 'operation.started') {
                    $startedOperations[$operationId] = [long]$event.timestamp_ms
                } elseif ($event.type -in @('operation.completed','operation.failed') -and
                          $startedOperations.ContainsKey($operationId)) {
                    $metric = [ordered]@{
                        operation_id = $operationId
                        elapsed_seconds = [Math]::Round(([long]$event.timestamp_ms - $startedOperations[$operationId]) / 1000.0, 3)
                        state = if ($event.type -eq 'operation.completed') { 'completed' } else { 'failed' }
                    }
                    $payload = if ($event.PSObject.Properties.Name -contains 'payload') { $event.payload } else { $null }
                    if ($null -ne $payload -and $payload.PSObject.Properties.Name -contains 'cache_hit') {
                        $metric.cache_hit = [bool]$payload.cache_hit
                    }
                    if ($null -ne $payload -and $payload.PSObject.Properties.Name -contains 'message') {
                        $metric.message = [string]$payload.message
                    }
                    $operationMetrics.Add([pscustomobject]$metric)
                    $startedOperations.Remove($operationId)
                }
            }
            $script:runMeasurements.Add([pscustomobject]@{
                project = [IO.Path]::GetFileName($project)
                elapsed_seconds = [Math]::Round($clock.Elapsed.TotalSeconds, 3)
                state = [string]$state.state
                completed_operations = [int]$state.progress.completed
                total_operations = [int]$state.progress.total
                error = $errorText
                operation_metrics = @($operationMetrics)
            })
            return $state
        }
    }
    throw "Workflow timed out: $project"
}

function Invoke-Case {
    $project = if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
        Join-Path $projectDir "mrm-shared-branches-$stamp.sf"
    } else {
        [IO.Path]::GetFullPath($ProjectPath)
    }
    $workflow = New-Workflow
    if (Test-Path -LiteralPath $project -PathType Container) {
        $current = Invoke-Tool 'get_workflow' @{ project_path = $project }
    } else {
        Invoke-Tool 'create' @{ project_path = $project; workflow_metadata = @{ name = $workflow.metadata.name } } | Out-Null
        $current = Invoke-Tool 'get_workflow' @{ project_path = $project }
    }
    $priorResults = @(Invoke-Tool 'get_result_inventory' @{ project_path = $project } |
        Where-Object status -eq 'published')
    $script:initialPublishedResultCount = $priorResults.Count
    $workflow.metadata.definition_revision = [int]$current.metadata.definition_revision
    $validation = Invoke-Tool 'validate_workflow' @{ project_path = $project; workflow = $workflow }
    if (-not $validation.valid) { throw ($validation.diagnostics | ConvertTo-Json -Depth 8 -Compress) }
    Invoke-Tool 'set_workflow' @{ project_path = $project; workflow = $workflow } | Out-Null
    $state = Invoke-WorkflowRun $project
    if ($state.state -ne 'completed' -or $state.progress.total -ne 11) {
        throw "Expected a completed 11-operation graph: $($state | ConvertTo-Json -Depth 24 -Compress)"
    }
    return $project
}

$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$mcp = $null
try {
    $env:STREAMFIND_SERVICE_ENDPOINT = $Endpoint
    $mcp = Start-StreamfindMcp -Executable (Join-Path $package 'bin/streamfind-mcp.exe') -Catalogue (Join-Path $package 'core/catalogue.duckdb')
    Initialize-Mcp $mcp | Out-Null
    $columns = @('analysis','target_id','sample_type','peak_id','response','response_ratio','final_concentration','status')
    $project = Invoke-Case
    $resultInventory = @(Invoke-Tool 'get_result_inventory' @{ project_path = $project })
    $publishedResultIds = @($resultInventory | Where-Object status -eq 'published' | ForEach-Object result_id)
    $initialRun = $script:runMeasurements | Where-Object project -eq ([IO.Path]::GetFileName($project)) | Select-Object -First 1
    if ($initialRun) { $initialRun | Add-Member -NotePropertyName result_ids -NotePropertyValue $publishedResultIds -Force }
    $manifestPath = Join-Path $bundle 'manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.version -ne 1 -or -not $manifest.calibration_id -or -not $manifest.method_signature -or
        $manifest.files.PSObject.Properties.Name.Count -ne 3) {
        throw "Expected a versioned integrity manifest for $bundle"
    }
    $baseline = @(Get-ResultRows $project 4 'mrm_quantification_result' $columns |
        Where-Object { $_.sample_type -in @('unknown','blank') } | Sort-Object analysis,target_id)
    $directRows = @(Get-ResultRows $project 7 'mrm_quantification_result' $columns | Sort-Object analysis,target_id)
    $regexRows = @(Get-ResultRows $project 13 'mrm_quantification_result' $columns | Sort-Object analysis,target_id)
    if (!$directRows.Count -or $directRows.Count -ne $regexRows.Count -or $directRows.Count -ne $baseline.Count) {
        throw "Unexpected result counts: baseline=$($baseline.Count), direct=$($directRows.Count), regex=$($regexRows.Count)"
    }
    $directJson = @($directRows | ForEach-Object { $_ | Select-Object $columns | ConvertTo-Json -Compress })
    $regexJson = @($regexRows | ForEach-Object { $_ | Select-Object $columns | ConvertTo-Json -Compress })
    $diff = @(Compare-Object $directJson $regexJson)
    if ($diff.Count) { throw "Direct and regex outputs differ for $($diff.Count) rows." }
    $baselineJson = @($baseline | ForEach-Object { $_ | Select-Object $columns | ConvertTo-Json -Compress })
    $baselineDiff = @(Compare-Object $baselineJson $directJson)
    if ($baselineDiff.Count) { throw "Combined and direct MRM results differ for $($baselineDiff.Count) rows." }

    # Close and reattach through the normal project-path API, then verify the
    # same published observation, model, method, and sample result IDs remain
    # readable from the persisted result store.
    Invoke-Tool 'close' @{ project_path = $project } | Out-Null
    $reopenedInventory = @(Invoke-Tool 'get_result_inventory' @{ project_path = $project })
    $reopenedPublishedIds = @($reopenedInventory | Where-Object status -eq 'published' | ForEach-Object result_id)
    $missingAfterReopen = @($publishedResultIds | Where-Object { $_ -notin $reopenedPublishedIds })
    if ($missingAfterReopen.Count) {
        throw "Project reopen lost published result IDs: $($missingAfterReopen -join ', ')"
    }
    foreach ($port in @('mrm_quantification_result','mrm_calibration_observations_result','mrm_calibration_models_result','mrm_quantification_method_result')) {
        $published = @($reopenedInventory | Where-Object {
            [string]$_.producer_instance -in @('4','5','6','7','10','13','14') -and
            [string]$_.contract_id -eq $port -and [string]$_.status -eq 'published'
        })
        if ($published.Count -eq 0) { throw "Project reopen lost the published $port results." }
    }
    $reopenedDirect = @(Get-ResultRows $project 7 'mrm_quantification_result' $columns | Sort-Object analysis,target_id)
    $reopenedJson = @($reopenedDirect | ForEach-Object { $_ | Select-Object $columns | ConvertTo-Json -Compress })
    if ($reopenedDirect.Count -ne $directRows.Count -or @(Compare-Object $directJson $reopenedJson).Count) {
        throw 'Direct quantification rows changed after closing and reopening the project handle.'
    }
    Write-Host "Project close and reattach preserved $($reopenedDirect.Count) direct quantification rows and calibration results."
    $calibration = @(Get-ResultRows $project 6 'mrm_calibration_models_result' @('target_id','model','fit_status','calibration_id'))
    $regexCalibration = @(Get-ResultRows $project 10 'mrm_calibration_models_result' @('target_id','model','fit_status','calibration_id'))
    $expectedModels = @{ diclofenac = 'wagner'; sulfamethoxazol = 'linear' }
    foreach ($models in @($calibration,$regexCalibration)) {
        $distinctModels = @($models | Group-Object target_id | ForEach-Object { $_.Group[0] })
        if ($distinctModels.Count -ne 2 -or @($distinctModels | Where-Object { $_.fit_status -ne 'ok' -or $expectedModels[[string]$_.target_id] -ne $_.model }).Count) {
            throw "Expected successful Wagner diclofenac and linear sulfamethoxazol models: $($models | ConvertTo-Json -Depth 6 -Compress)"
        }
    }
    $directIds = @($calibration | ForEach-Object calibration_id | Sort-Object -Unique)
    $regexIds = @($regexCalibration | ForEach-Object calibration_id | Sort-Object -Unique)
    if ($directIds.Count -ne 1 -or $regexIds.Count -ne 1 -or $directIds[0] -eq $regexIds[0]) { throw 'Expected separately identified calibration results for direct and regex paths.' }
    $calibration | Group-Object target_id | ForEach-Object { $_.Group[0] } | Select-Object target_id,model,fit_status | Format-Table
    Write-Host "Combined and direct results match for $($directRows.Count) sample rows; direct and regex results also match."
    Write-Host 'Both new calibration branches fit Wagner diclofenac and linear sulfamethoxazol. Shared peak finding ran once in the validated 11-operation graph.'

    $workflow = New-Workflow
    $workflow.operations = @($workflow.operations | Where-Object id -in @(1, 2, 3))
    $workflow.connections = @($workflow.connections | Where-Object { $_.source_operation -le 3 -and $_.target_operation -le 3 })
    $sourceWorkflow = New-Workflow
    $assignments = @($sourceWorkflow.operations | Where-Object id -eq 7 | ForEach-Object { $_.parameters.mrm_quantification_analyses_assignments })
    $workflow.operations += @(
        @{ id = 15; operation = 'mass_spec.chromatograms.load_mrm_calibration'; inputs = @{};
           parameters = @{ calibration_directory = $bundle }; position = @{ x = 1700; y = 450 } },
        @{ id = 16; operation = 'mass_spec.chromatograms.mrm_quantification'; inputs = @{};
           parameters = @{ mrm_quantification_analyses_assignments = $assignments }; position = @{ x = 2050; y = 450 } }
    )
    foreach ($port in @('mrm_calibration_observations_result', 'mrm_calibration_models_result', 'mrm_quantification_method_result')) {
        $workflow.connections += @{ source_operation = 15; source_port = $port; target_operation = 16; target_port = $port }
    }
    $workflow.connections += @{
        source_operation = 3; source_port = 'chromatogram_peaks_result'
        target_operation = 16; target_port = 'chromatogram_peaks_result'
    }
    $fresh = Join-Path $projectDir "mrm-reloaded-$stamp.sf"
    Invoke-Tool 'create' @{ project_path = $fresh; workflow_metadata = @{ name = $workflow.metadata.name } } | Out-Null
    $workflow.metadata.definition_revision = [int](Invoke-Tool 'get_workflow' @{ project_path = $fresh }).metadata.definition_revision
    Invoke-Tool 'set_workflow' @{ project_path = $fresh; workflow = $workflow } | Out-Null
    $loadedState = Invoke-WorkflowRun $fresh
    if ($loadedState.state -ne 'completed') {
        throw "Disk calibration use failed: $($loadedState | ConvertTo-Json -Depth 24 -Compress)"
    }
    $loadedRows = @(Get-ResultRows $fresh 16 'mrm_quantification_result' $columns | Sort-Object analysis,target_id)
    $loadedJson = @($loadedRows | ForEach-Object { $_ | Select-Object $columns | ConvertTo-Json -Compress })
    if ($loadedRows.Count -ne $directRows.Count -or @(Compare-Object $directJson $loadedJson).Count) {
        throw 'Disk calibration results differ from the directly connected results.'
    }
    Write-Host "Disk calibration produced $($loadedRows.Count) matching rows in a separate project."

    # A cached load must not accept a bundle whose contents no longer match its manifest.
    $originalManifest = [IO.File]::ReadAllText($manifestPath)
    try {
        $manifest.files.'quantification-method.arrow' = 'fnv1a64:0000000000000000'
        $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        $corruptState = Invoke-WorkflowRun $fresh
        $corruptDiagnostic = $corruptState | ConvertTo-Json -Depth 24 -Compress
        if ($corruptState.state -ne 'failed' -or $corruptDiagnostic -notlike '*Calibration file checksum does not match*') {
            throw "Expected the altered calibration bundle to fail integrity validation: $corruptDiagnostic"
        }
    } finally {
        [IO.File]::WriteAllText($manifestPath, $originalManifest)
    }

    $differentMethod = $sourceWorkflow.operations | Where-Object operation -eq 'mass_spec.chromatograms.mrm_calibration' | ForEach-Object { $_.parameters.mrm_quantification_method }
    $differentMethod | Where-Object role -eq 'analyte' | ForEach-Object { $_.response_metric = 'height' }
    $mismatchReferences = @($sourceWorkflow.operations | Where-Object id -eq 6 | ForEach-Object { $_.parameters.mrm_calibration_analyses_assignments })
    $workflow.operations += @{ id = 17; operation = 'mass_spec.chromatograms.mrm_calibration';
        inputs = @{}; parameters = @{ mrm_quantification_method = $differentMethod; mrm_calibration_analyses_assignments = $mismatchReferences; transition_tolerance_ppm = 30.0 } }
    $workflow.connections = @($workflow.connections | Where-Object { $_.target_operation -ne 16 -or $_.target_port -ne 'mrm_quantification_method_result' })
    $workflow.connections += @(
        @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = 17; target_port = 'chromatogram_peaks_result' },
        @{ source_operation = 17; source_port = 'mrm_quantification_method_result'; target_operation = 16; target_port = 'mrm_quantification_method_result' }
    )
    $workflow.metadata.definition_revision = [int](Invoke-Tool 'get_workflow' @{ project_path = $fresh }).metadata.definition_revision
    Invoke-Tool 'set_workflow' @{ project_path = $fresh; workflow = $workflow } | Out-Null
    $mismatch = Invoke-WorkflowRun $fresh
    $mismatchDiagnostic = $mismatch | ConvertTo-Json -Depth 24 -Compress
    if ($mismatch.state -ne 'failed' -or $mismatchDiagnostic -notlike '*does not match the method used to fit this calibration*') {
        throw "Expected a different method to be rejected: $mismatchDiagnostic"
    }
    Write-Host 'The altered checksum and the incompatible MRM method were both rejected.'

    $fileHashes = @{}
    foreach ($path in @($raw, "$raw.scan")) {
        $fileHashes[[IO.Path]::GetFileName($path)] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $report = [pscustomobject]@{
        source_files = $fileHashes
        package_executable = (Join-Path $package 'bin/streamfind.exe')
        package_executable_sha256 = (Get-FileHash -LiteralPath (Join-Path $package 'bin/streamfind.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
        endpoint = $Endpoint
        project = [IO.Path]::GetFileName($project)
        run_count = $script:runMeasurements.Count
        initial_published_result_count = $script:initialPublishedResultCount
        published_result_ids = $publishedResultIds
        compared_sample_rows = $directRows.Count
        initial_project_cache_state = if ($script:initialPublishedResultCount -eq 0) {
            'no published results existed at test start; per-operation cache status is recorded from workflow events'
        } else {
            "$($script:initialPublishedResultCount) published results existed at test start; per-operation cache status is recorded from workflow events"
        }
        performance_scope = 'workflow and per-operation elapsed times with cache-hit telemetry; viewer timings are not recorded'
        run_measurements = @($script:runMeasurements)
    }
    $reportPath = Join-Path $root "tmp/logs/mrm-calibration-reuse-$stamp.json"
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding utf8
    Write-Host "Performance and provenance record: $reportPath"


} finally {
    if ($script:mcp) { Stop-StreamfindMcp $script:mcp }
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
}
