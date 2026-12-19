[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$DataRoot,
    [Parameter(Mandatory)][string]$ServiceEndpoint,
    [string]$ProjectName = 'l3b-numeric-review'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).Path
. (Join-Path $root 'scripts/shared/mcp-common.ps1')
if ($ProjectName -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]*$') { throw 'Invalid project name' }
$project = Join-Path $root "tmp/projects/$ProjectName.sf"
if (Test-Path -LiteralPath $project) { throw "Project already exists: $project" }
$package = Join-Path $root 'tmp/packaged_build'
$exe = Join-Path $package 'bin/streamfind-mcp.exe'
$catalogue = Join-Path $package 'core/catalogue.duckdb'
if (-not (Test-Path -LiteralPath $catalogue)) { throw "Package catalogue not found: $catalogue" }

$operations = [Collections.Generic.List[object]]::new()
$connections = [Collections.Generic.List[object]]::new()
function Add-Node($operation, $parameters = @{}) {
    $id = $operations.Count + 1
    $operations.Add(@{ id = $id; operation = $operation; parameters = $parameters })
    return $id
}
function Connect-Node($source, $output, $target, $targetPort) {
    $connections.Add(@{ source_operation = $source; source_port = $output
        target_operation = $target; target_port = $targetPort })
}
$prepared = @()
foreach ($role in @('SAMPLE', 'BLANK')) {
    foreach ($replicate in 1..3) {
        $file = (Resolve-Path -LiteralPath (Join-Path $DataRoot "2/2${role}_$replicate.CSV")).Path
        $read = Add-Node 'streamfind.inputs.read_csv' @{
            csv_input_path = $file; header = $false; delimiter = "`t"; encoding = 'utf-16'
            column_names = @('x', 'y'); column_types = @('real', 'real')
        }
        $pair = Add-Node 'streamfind.converters.table_xy_to_arrays' @{
            x_column = 'x'; y_column = 'y'
            x_values_definition = 'Coordinate from the first column.'
            y_values_definition = 'Signal from the second column.'
        }
        Connect-Node $read 'table' $pair 'table'
        # The supplied files already contain ordered, finite coordinate/signal pairs.
        $prepared += $pair
    }
}
$grid = Add-Node 'streamfind.array_operations.common_grid'
foreach ($pair in $prepared) { Connect-Node $pair 'x_values' $grid 'coordinates' }
$aligned = @()
foreach ($pair in $prepared) {
    $interpolate = Add-Node 'streamfind.array_operations.interpolate'
    Connect-Node $pair 'x_values' $interpolate 'x'
    Connect-Node $pair 'y_values' $interpolate 'y'
    Connect-Node $grid 'grid' $interpolate 'grid'
    $aligned += $interpolate
}
function Add-Stack($gridNode, $sources, $port) {
    $stack = Add-Node 'streamfind.array_operations.stack_rows'
    foreach ($source in $sources) { Connect-Node $source $port $stack 'rows' }
    return $stack
}
$sample = Add-Stack $grid $aligned[0..2] 'values'
$blank = Add-Stack $grid $aligned[3..5] 'values'
$blankStats = Add-Node 'streamfind.array_operations.summarize_rows'
Connect-Node $blank 'matrix' $blankStats 'matrix'
$correct = Add-Node 'streamfind.array_operations.subtract_reference'
Connect-Node $sample 'matrix' $correct 'matrix'
Connect-Node $blankStats 'mean' $correct 'reference'
$correctStats = Add-Node 'streamfind.array_operations.summarize_rows'
Connect-Node $correct 'matrix' $correctStats 'matrix'
$baseline = Add-Node 'streamfind.array_operations.robust_baseline'
Connect-Node $correctStats 'mean' $baseline 'signal'
$final = Add-Node 'streamfind.array_operations.subtract_reference'
Connect-Node $correct 'matrix' $final 'matrix'
Connect-Node $baseline 'baseline' $final 'reference'
$finalStats = Add-Node 'streamfind.array_operations.summarize_rows'
Connect-Node $final 'matrix' $finalStats 'matrix'
$peaks = Add-Node 'streamfind.array_operations.detect_peaks'
Connect-Node $grid 'grid' $peaks 'x'
Connect-Node $finalStats 'mean' $peaks 'signal'
$match = Add-Node 'streamfind.array_operations.match_peak' @{ target = 1.712; tolerance = 0.05 }
Connect-Node $peaks 'peaks' $match 'peaks'
$sampleStats = Add-Node 'streamfind.array_operations.summarize_rows'
Connect-Node $sample 'matrix' $sampleStats 'matrix'
$workflow = @{
    metadata = @{ name = $ProjectName; description = 'Generic numerical operations, six explicitly bound traces'
        schema_version = 3; workflow_id = $ProjectName; version = 1; definition_revision = 1 }
    operations = $operations.ToArray(); connections = $connections.ToArray()
}

$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$process = $null
try {
    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $process = Start-StreamfindMcp -Executable $exe -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process 2 'create' @{ project_path = $project; metadata = @{ name = $ProjectName }
        workflow_metadata = @{ name = $ProjectName; description = $workflow.metadata.description } } | Out-Null
    $current = Invoke-McpTool $process 3 'get_workflow' @{ project_path = $project }
    $workflow.metadata.definition_revision = [int]$current.metadata.definition_revision
    $validation = Invoke-McpTool $process 4 'validate_workflow' @{ project_path = $project; workflow = $workflow }
    if (-not $validation.valid) { throw "Workflow validation failed: $($validation | ConvertTo-Json -Depth 20 -Compress)" }
    Invoke-McpTool $process 5 'set_workflow' @{ project_path = $project; workflow = $workflow } | Out-Null
    $workflow | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath (Join-Path $root "tmp/projects/$ProjectName.workflow.json") -Encoding utf8
    $run = Invoke-McpTool $process 6 'run_workflow' @{ project_path = $project }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $requestId = 7
    $readFailures = 0
    while ($true) {
        if ($clock.Elapsed.TotalMinutes -gt 15) { throw 'Workflow execution timed out' }
        Start-Sleep -Seconds 2
        try {
            $state = Invoke-McpTool $process $requestId 'get_workflow_execution' @{ project_path = $project }
            $readFailures = 0
        } catch {
            $readFailures++
            if ($readFailures -ge 10) { throw }
            continue
        }
        $requestId++
        if ($state.state -notin @('queued', 'running', 'cancelling')) { break }
    }
    if ($state.state -ne 'completed') { throw "Workflow failed: $($state | ConvertTo-Json -Depth 20 -Compress)" }
    $inventory = @(Invoke-McpTool $process $requestId 'get_result_inventory' @{ project_path = $project })
    if ($inventory.Count -eq 0) { throw 'Completed workflow published no results' }
    Write-Host "Published results: $($inventory.Count); project: $project"
} finally {
    if ($process) { Stop-StreamfindMcp $process }
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
}
