[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BundlePath,
    [string]$ComparisonBundlePath,
    [string]$Endpoint = 'http://127.0.0.1:8791'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).Path
. (Join-Path $root 'scripts/shared/mcp-common.ps1')
$bundle = (Resolve-Path -LiteralPath $BundlePath).Path
$comparisonBundle = if ([string]::IsNullOrWhiteSpace($ComparisonBundlePath)) {
    Get-ChildItem (Join-Path $root 'tmp/projects') -Directory -Filter 'mrm-calibration-bundle-*' |
        Where-Object FullName -ne $bundle |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'manifest.json') -PathType Leaf } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
} else {
    (Resolve-Path -LiteralPath $ComparisonBundlePath).Path
}
if (-not $comparisonBundle) { throw 'A second complete calibration bundle is required for mixed-bundle validation.' }
if ($comparisonBundle -eq $bundle) { throw 'The comparison bundle must be different from the bundle under test.' }
$manifestPath = Join-Path $bundle 'manifest.json'
$calibrationPath = Join-Path $bundle 'calibration.arrow'
$package = Join-Path $root 'tmp/packaged_build'
$projectPath = Join-Path $root "tmp/projects/mrm-bundle-contract-$([Guid]::NewGuid().ToString('N').Substring(0,10)).sf"
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$mcp = $null

function Invoke-Tool([string]$name, [hashtable]$arguments) {
    $script:toolId++
    Invoke-McpTool $script:mcp $script:toolId $name $arguments
}

function Invoke-WorkflowRun {
    Invoke-Tool 'run_workflow' @{ project_path = $projectPath } | Out-Null
    $session = (Invoke-RestMethod "$Endpoint/projects").projects |
        Where-Object project_path -eq $projectPath | Select-Object -First 1
    if (-not $session.session_id) { throw "No service session for $projectPath" }
    $script:sessionId = $session.session_id
    $stateUrl = "$Endpoint/projects/$($session.session_id)/workflow/state"
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 60) {
        Start-Sleep -Milliseconds 250
        $state = Invoke-RestMethod $stateUrl -TimeoutSec 10
        if ($state.state -notin @('queued','running','cancelling')) {
            $clock.Stop()
            return $state
        }
    }
    throw "Calibration bundle contract check timed out for $projectPath"
}

function Set-ExpectedFailure([string]$case, [string]$message) {
    $state = Invoke-WorkflowRun
    $details = $state | ConvertTo-Json -Depth 20 -Compress
    $events = Invoke-RestMethod "$Endpoint/projects/$script:sessionId/workflow/events?limit=200"
    $failure = @($events.events | Where-Object type -eq 'workflow.failed' | Sort-Object event_id -Descending | Select-Object -First 1)
    if ($failure.Count) { $details += ' ' + [string]$failure[0].payload.message }
    if ($state.state -ne 'failed' -or $details -notlike "*$message*") {
        throw "Expected bundle case '$case' to fail with '$message': $details"
    }
    Write-Host "PASS $case ($($state.progress.error))"
}

try {
    $env:STREAMFIND_SERVICE_ENDPOINT = $Endpoint
    $mcp = Start-StreamfindMcp -Executable (Join-Path $package 'bin/streamfind-mcp.exe') `
        -Catalogue (Join-Path $package 'core/catalogue.duckdb')
    Initialize-Mcp $mcp | Out-Null
    $script:toolId = 2
    $template = Get-Content (Join-Path $root 'cpp/plugins/mass_spec/resources/workflows/mrm-calibration.json') `
        -Raw | ConvertFrom-Json -AsHashtable
    $template.metadata.name = 'MRM calibration bundle contract validation'
    $template.operations = @(@{
        id = 1
        operation = 'mass_spec.chromatograms.load_mrm_calibration'
        inputs = @{}
        parameters = @{ calibration_directory = $bundle }
        position = @{ x = 600; y = 350 }
    })
    $template.connections = @()

    Invoke-Tool 'create' @{ project_path = $projectPath; workflow_metadata = @{ name = $template.metadata.name } } | Out-Null
    $template.metadata.definition_revision = [int](Invoke-Tool 'get_workflow' @{ project_path = $projectPath }).metadata.definition_revision
    $validation = Invoke-Tool 'validate_workflow' @{ project_path = $projectPath; workflow = $template }
    if (-not $validation.valid) { throw ($validation.diagnostics | ConvertTo-Json -Depth 8 -Compress) }
    Invoke-Tool 'set_workflow' @{ project_path = $projectPath; workflow = $template } | Out-Null

    $valid = Invoke-WorkflowRun
    if ($valid.state -ne 'completed') { throw "Valid calibration bundle did not load: $($valid | ConvertTo-Json -Depth 20 -Compress)" }
    $inventory = @(Invoke-Tool 'get_result_inventory' @{ project_path = $projectPath })
    foreach ($contract in @('mrm_quantification_method_result', 'mrm_calibration_observations_result', 'mrm_calibration_models_result')) {
        if (@($inventory | Where-Object { $_.contract_id -eq $contract -and $_.status -eq 'published' }).Count -eq 0) {
            throw "Valid bundle did not publish $contract."
        }
    }
    Write-Host 'PASS valid bundle publishes method, calibration, and model tables.'

    $originalManifest = [IO.File]::ReadAllText($manifestPath)
    $originalCalibration = [IO.File]::ReadAllBytes($calibrationPath)
    try {
        $manifest = $originalManifest | ConvertFrom-Json

        $manifest.version = 999
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        Set-ExpectedFailure 'unsupported version' 'Unsupported calibration bundle version'

        $manifest = $originalManifest | ConvertFrom-Json
        $manifest.files.PSObject.Properties.Remove('calibration-models.arrow')
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        Set-ExpectedFailure 'incomplete file manifest' 'Calibration bundle manifest is incomplete'

        $manifest = $originalManifest | ConvertFrom-Json
        $manifest.calibration_id = 'intentionally-mixed-calibration-id'
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        Set-ExpectedFailure 'mixed calibration identity' 'Calibration bundle ID does not match its manifest'

        $manifest = $originalManifest | ConvertFrom-Json
        $otherManifest = Get-Content (Join-Path $comparisonBundle 'manifest.json') -Raw | ConvertFrom-Json
        [IO.File]::Copy((Join-Path $comparisonBundle 'calibration.arrow'), $calibrationPath, $true)
        $manifest.files.'calibration.arrow' = $otherManifest.files.'calibration.arrow'
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        Set-ExpectedFailure 'observations mixed across calibration IDs' 'Calibration rows contain different IDs'

        $manifest = $originalManifest | ConvertFrom-Json
        $manifest.files.'quantification-method.arrow' = 'fnv1a64:0000000000000000'
        $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
        Set-ExpectedFailure 'bad file checksum' 'Calibration file checksum does not match'
    } finally {
        [IO.File]::WriteAllBytes($calibrationPath, $originalCalibration)
        [IO.File]::WriteAllText($manifestPath, $originalManifest)
    }
} finally {
    if ($mcp) { Stop-StreamfindMcp $mcp }
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
}
