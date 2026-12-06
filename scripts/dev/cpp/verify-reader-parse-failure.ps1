[CmdletBinding()]
param(
    [string]$InputPath = '',
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [switch]$ReadRawSpectrum
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$uri = $null
if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$uri) -or
    $uri.Scheme -notin @('http', 'https') -or $uri.Host -notin @('127.0.0.1', 'localhost') -or
    $uri.Port -lt 8791 -or $uri.Port -gt 8890) {
    throw 'Packaged service endpoint must be local and use a worktree port from 8791 through 8890.'
}

$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
$serviceCli = Join-Path $packageRoot 'bin\streamfind.exe'
$catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
$scratchRoot = Join-Path $repoRoot 'tmp\scratch'
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$logRoot = Join-Path $repoRoot 'tmp\logs'
$runId = [Guid]::NewGuid().ToString('N')
$generatedInput = [string]::IsNullOrWhiteSpace($InputPath)
if ($generatedInput) {
    $inputPath = Join-Path $scratchRoot "malformed-reader-$runId.mzXML"
} else {
    $inputPath = (Resolve-Path -LiteralPath $InputPath -ErrorAction Stop).Path
    $scratchPrefix = [IO.Path]::GetFullPath($scratchRoot).TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $inputPath.StartsWith($scratchPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "InputPath must be a fixture under the worktree tmp/scratch directory: $scratchRoot"
    }
}
$database = Join-Path $projectRoot "reader-parse-failure-$runId.sf"
$reportPath = Join-Path $repoRoot "tmp\reader-parity\errors\reader-parse-failure-$runId.json"
$transcriptPath = Join-Path $logRoot "reader-parse-failure-$runId.log"
$script:requestId = 2
$process = $null

foreach ($required in @($executable, $serviceCli, $catalogue)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required worktree package file is missing: $required"
    }
}
New-Item -ItemType Directory -Force -Path $scratchRoot, $projectRoot, $logRoot, (Split-Path $reportPath) | Out-Null
if ($generatedInput) {
    Set-Content -LiteralPath $inputPath -Encoding utf8 -Value '<?xml version="1.0"?><mzXML><msRun><scan num="1">'
}

Start-Transcript -LiteralPath $transcriptPath | Out-Null
try {
    $status = (& $serviceCli service status 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0 -or $status -notmatch [regex]::Escape($uri.AbsoluteUri.TrimEnd('/'))) {
        throw "The isolated packaged service is not healthy at $ServiceEndpoint`: $status"
    }
    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $env:STREAMFIND_CATALOGUE = $catalogue
    $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process $script:requestId 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $script:requestId++

    $operations = [System.Collections.Generic.List[object]]::new()
    $operations.Add(@{
            id = 1
            operation = 'mass_spec.base.read_mass_spec_files'
            parameters = @{ source_paths = @($inputPath) }
            inputs = @{}
            position = @{}
        })
    $connections = [System.Collections.Generic.List[object]]::new()
    $failureOperationId = 1
    if ($ReadRawSpectrum) {
        $operations.Add(@{
            id = 2
            operation = 'mass_spec.base.get_raw_spectra'
            parameters = @{
                analysis_names = @()
                indices = @(0)
                levels = @()
                min_intensity_ms1 = -1.7976931348623157E+308
                min_intensity_ms2 = -1.7976931348623157E+308
            }
            inputs = @{}
            position = @{}
        })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = 2; target_port = 'spectra_headers_result' })
        $failureOperationId = 2
    }
    $workflow = @{
        metadata = @{
            name = 'Verify reader parse failure'
            description = 'Run the streamfind development workflow for verify reader parse failure.'
            schema_version = 3
            workflow_id = 'verify-reader-parse-failure'
            version = 1
            definition_revision = 1
        }
        operations = @($operations.ToArray())
        connections = @($connections.ToArray())
    }
    $workflowInfo = Invoke-McpTool $process $script:requestId 'get_workflow' @{ project_path = $database }
    $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $process $script:requestId 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null
    $script:requestId++
    $validation = Invoke-McpTool $process $script:requestId 'validate_workflow' @{ project_path = $database; workflow = $workflow }
    $script:requestId++
    if (-not $validation.valid) {
        throw "Reader-failure workflow did not validate: $($validation | ConvertTo-Json -Depth 8 -Compress)"
    }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null
    $script:requestId++

    $deadline = [DateTime]::UtcNow.AddMinutes(2)
    do {
        Start-Sleep -Milliseconds 500
        $execution = Invoke-McpTool $process $script:requestId 'get_workflow_execution' @{ project_path = $database }
        $script:requestId++
        $state = [string]$execution.state
        if ($state -notin @('queued', 'running', 'cancelling')) { break }
        if ([DateTime]::UtcNow -gt $deadline) { throw 'Malformed-input workflow did not terminate within two minutes.' }
    } while ($true)

    if ($state -ne 'failed') {
        throw "Reader input unexpectedly ended in workflow state '$state'."
    }
    $errorText = $execution | ConvertTo-Json -Depth 12 -Compress
    if ($errorText.Length -gt 8192) {
        throw "Malformed-input error response exceeded the 8 KiB diagnostic limit ($($errorText.Length) characters)."
    }

    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
    $script:requestId++
    $inventoryAfterReopen = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    $failedOperationArtifacts = @($inventoryAfterReopen | Where-Object {
        [string]$_.producer_instance -eq [string]$failureOperationId -and [string]$_.status -eq 'published'
    })
    if ($failedOperationArtifacts.Count -gt 0) {
        throw "Failed reader operation $failureOperationId published $($failedOperationArtifacts.Count) result artifacts."
    }
    $upstreamArtifacts = @($inventoryAfterReopen | Where-Object {
        [string]$_.producer_instance -eq '1' -and [string]$_.status -eq 'published'
    })

    $report = @{
        input = $inputPath
        failure_operation_id = $failureOperationId
        raw_spectrum_requested = [bool]$ReadRawSpectrum
        workflow_state = $state
        bounded_error_characters = $errorText.Length
        workflow_diagnostic_json = $errorText
        failed_operation_published_artifacts_after_reopen = $failedOperationArtifacts.Count
        upstream_published_artifacts_after_reopen = $upstreamArtifacts.Count
        project_reopen_checked = $true
        result_inventory_rows_after_reopen = $inventoryAfterReopen.Count
        passed = $true
    }
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding utf8
    Write-Host "Reader failure passed for '$inputPath': diagnostic=$errorText; failed operation published no artifacts; upstream artifacts after reopen=$($upstreamArtifacts.Count). Report: $reportPath"
} finally {
    if ($null -ne $process) {
        try {
            if (-not $process.HasExited -and (Test-Path -LiteralPath $database)) {
                Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
            }
        } catch {
            Write-Warning "Could not close failure-test project: $($_.Exception.Message)"
        }
        Stop-StreamfindMcp $process
    }
    if ($generatedInput) {
        Remove-Item -LiteralPath $inputPath -Force -ErrorAction SilentlyContinue
    }
    Stop-Transcript | Out-Null
}
