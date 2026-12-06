[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$InputPath,
    [Parameter(Mandatory = $true)][string]$SpectrumIndices,
    [Parameter(Mandatory = $true)][ValidateSet(-1, 1)][int]$Polarity,
    [Parameter(Mandatory = $true)][string]$ExportPath,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791'
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$inputFile = (Resolve-Path $InputPath -ErrorAction Stop).Path
$exportFile = [IO.Path]::GetFullPath((Join-Path $repoRoot $ExportPath))
$exportRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'tmp\reader-parity')).TrimEnd('\') + '\'
if (-not $exportFile.StartsWith($exportRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Profile exports must be under tmp/reader-parity: $exportFile"
}
$selectedIndices = @()
try { $selectedIndices = @($SpectrumIndices -split '[,; ]+' | Where-Object { $_ } | ForEach-Object { [int]::Parse($_) }) }
catch { throw "SpectrumIndices must be comma-, semicolon-, or space-separated integers: $SpectrumIndices" }
if ($selectedIndices.Count -eq 0 -or @($selectedIndices | Where-Object { $_ -lt 0 }).Count -gt 0 -or
    @($selectedIndices | Select-Object -Unique).Count -ne $selectedIndices.Count) {
    throw 'SpectrumIndices must contain unique non-negative indices.'
}
$uri = $null
if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$uri) -or
    $uri.Scheme -notin @('http', 'https') -or $uri.Host -notin @('127.0.0.1', 'localhost') -or
    $uri.Port -lt 8791 -or $uri.Port -gt 8890) {
    throw 'ServiceEndpoint must be local and use a worktree port from 8791 through 8890.'
}
$ServiceEndpoint = $uri.AbsoluteUri.TrimEnd('/')
$cli = Join-Path $packageRoot 'bin\streamfind.exe'
$mcpExecutable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
$catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
$logPath = Join-Path $repoRoot 'tmp\logs\agilent-qtof-profile-public-reader.log'
New-Item -ItemType Directory -Force -Path (Split-Path $exportFile -Parent),(Split-Path $logPath) | Out-Null
Start-Transcript -Path $logPath -Append | Out-Null
$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH
$process = $null
$script:requestId = 2

function Invoke-ReaderTool {
    param([Parameter(Mandatory = $true)][string]$Name, [Parameter(Mandatory = $true)][hashtable]$Arguments)
    $id = $script:requestId
    $script:requestId++
    return Invoke-McpTool $script:process $id $Name $Arguments
}

function Get-PublishedRows {
    param(
        [Parameter(Mandatory = $true)][string]$Database,
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$Port,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$PageSize = 10000
    )
    $matches = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $Producer -and
            [string]$_.contract_id -eq $Port -and
            [string]$_.status -eq 'published'
        })
    if ($matches.Count -ne 1) { throw "Expected one published $Producer/$Port result; found $($matches.Count)." }
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = Invoke-ReaderTool 'request_result' @{
            project_path = $Database
            result_id = [string]$matches[0].result_id
            include_data = $true
            columns = $Columns
            limit = $PageSize
            offset = $offset
        }
        foreach ($row in @($page.data)) { $rows.Add($row) }
        $offset += [int]$page.returned_rows
        if ([int]$page.returned_rows -eq 0 -and [bool]$page.has_more) {
            throw "Empty intermediate page for $Producer/$Port at offset $offset."
        }
    } while ([bool]$page.has_more)
    return $rows.ToArray()
}

try {
    $status = (& $cli service status 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0 -or $status -notmatch [regex]::Escape("Endpoint: $ServiceEndpoint")) {
        throw "The worktree packaged service is not running at $ServiceEndpoint. Status: $status"
    }
    $env:STREAMFIND_CATALOGUE = $catalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
    $script:process = Start-StreamfindMcp -Executable $mcpExecutable -Catalogue $catalogue
    Initialize-Mcp $script:process | Out-Null

    $stem = [IO.Path]::GetFileNameWithoutExtension($inputFile)
    $database = Join-Path $repoRoot ("tmp\projects\agilent-qtof-profile-{0}-{1}.sf" -f $stem,[Guid]::NewGuid().ToString('N'))
    Invoke-ReaderTool 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $workflow = @{
        metadata = @{
            name = 'Verify agilent qtof profile'
            description = 'Run the streamfind development workflow for verify agilent qtof profile.'
            schema_version = 3
            workflow_id = 'verify-agilent-qtof-profile'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($inputFile) }; inputs = @{}; position = @{} },
            @{ id = 2; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = $selectedIndices }; inputs = @{}; position = @{} },
            @{ id = 3; operation = 'mass_spec.base.get_raw_spectra'; parameters = @{ analysis_names = @(); indices = $selectedIndices; polarity = $Polarity; min_intensity_ms1 = 0; min_intensity_ms2 = 0 }; inputs = @{}; position = @{} }
        )
        connections = @(
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' },
            @{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = 2; target_port = 'spectra_headers_result' },
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 3; target_port = 'analyses_result' },
            @{ source_operation = 2; source_port = 'spectra_headers_result'; target_operation = 3; target_port = 'spectra_headers_result' }
        )
    }
    $revision = (Invoke-ReaderTool 'get_workflow' @{ project_path = $database }).metadata.definition_revision
    $workflow.metadata.definition_revision = [int]$revision
    Invoke-ReaderTool 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null
    $validation = Invoke-ReaderTool 'validate_workflow' @{ project_path = $database; workflow = $workflow }
    if (-not $validation.valid) { throw "Invalid QTOF profile workflow: $($validation | ConvertTo-Json -Compress -Depth 8)" }
    Invoke-ReaderTool 'run_workflow' @{ project_path = $database } | Out-Null
    do {
        Start-Sleep -Milliseconds 500
        $execution = Invoke-ReaderTool 'get_workflow_execution' @{ project_path = $database }
        $state = [string]$execution.state
        if ($state -in @('failed', 'cancelled', 'canceled')) {
            throw "QTOF profile workflow ended in $($state): $($execution | ConvertTo-Json -Compress -Depth 8)"
        }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') { throw "Unexpected QTOF profile workflow state: $state" }

    $inventory = @(Invoke-ReaderTool 'get_result_inventory' @{ project_path = $database })
    Invoke-ReaderTool 'close' @{ project_path = $database } | Out-Null
    $inventory = @(Invoke-ReaderTool 'get_result_inventory' @{ project_path = $database })
    $summary = @(Get-PublishedRows $database $inventory '1' 'analyses_result' @('analysis', 'file_path', 'format', 'number_spectra', 'number_chromatograms') 1000)
    if ($summary.Count -ne 1) { throw "Expected exactly one analysis summary row; got $($summary.Count)." }
    $headers = @(Get-PublishedRows $database $inventory '2' 'spectra_headers_result' @(
            'analysis', 'index', 'scan', 'array_length', 'polarity', 'level', 'mode', 'lowmz', 'highmz', 'rt', 'mobility',
            'tic', 'bpmz', 'bpint', 'precursor_mz', 'precursor_intensity', 'window_mz', 'window_mzlow', 'window_mzhigh', 'activation_ce'
        ) 1000 | Sort-Object { [int]$_.index })
    $actualIndices = @($headers | ForEach-Object { [int]$_.index } | Sort-Object)
    $expectedIndices = @($selectedIndices | Sort-Object)
    if ($headers.Count -ne $expectedIndices.Count -or ($actualIndices -join ',') -cne ($expectedIndices -join ',')) {
        throw "Public spectrum header indices differ. Expected $($expectedIndices -join ','); got $($actualIndices -join ',')."
    }
    $points = @(Get-PublishedRows $database $inventory '3' 'spectra_result' @('rt', 'mz', 'intensity'))
    $expectedPointCount = [int64](($headers | Measure-Object -Property array_length -Sum).Sum)
    if ($points.Count -ne $expectedPointCount) { throw "Public array export has $($points.Count) rows, header lengths total $expectedPointCount." }
    $arrays = [ordered]@{}
    $offset = 0
    foreach ($header in $headers) {
        $count = [int]$header.array_length
        if ($count -lt 0 -or $offset + $count -gt $points.Count) { throw "Invalid array length for selected scan index $($header.index)." }
        $scanPoints = [System.Collections.Generic.List[object]]::new()
        for ($pointIndex = 0; $pointIndex -lt $count; $pointIndex++) {
            $row = $points[$offset + $pointIndex]
            $scanPoints.Add([pscustomobject]@{ rt = [double]$row.rt; mz = [double]$row.mz; intensity = [double]$row.intensity })
        }
        $arrays[[string][int]$header.index] = @($scanPoints)
        $offset += $count
    }
    $export = [pscustomobject]@{
        source_path = $inputFile
        analysis = $summary[0].analysis
        summary = $summary
        spectra_headers = $headers
        selected_spectrum_headers = $headers
        spectra_points = $arrays
    }
    [IO.File]::WriteAllText($exportFile, (ConvertTo-Json -InputObject $export -Depth 10 -Compress), [Text.UTF8Encoding]::new($false))
    Write-Host "Public reader exported $($headers.Count) selected spectra and $($points.Count) profile points to $exportFile"
} finally {
    if ($null -ne $script:process) { Stop-StreamfindMcp $script:process }
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    $env:PATH = $previousPath
    Stop-Transcript | Out-Null
}
