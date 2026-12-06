[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$MzmlPath,
    [string]$SpectrumIndices = '',
    [switch]$Packaged,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$MzmlPath = (Resolve-Path -LiteralPath $MzmlPath -ErrorAction Stop).Path
if ([IO.Path]::GetExtension($MzmlPath) -ine '.mzML') { throw "Expected an mzML input: $MzmlPath" }
try {
    $selectedSpectrumIndices = @($SpectrumIndices -split '[,; ]+' | Where-Object { $_ } | ForEach-Object { [int]::Parse($_) })
} catch {
    throw "SpectrumIndices must be comma-, semicolon-, or space-separated integers: $SpectrumIndices"
}
if (@($selectedSpectrumIndices | Where-Object { $_ -lt 0 }).Count -gt 0) { throw 'Spectrum indices must be non-negative.' }

if (-not $SkipBuild) {
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mass_spec_plugin
    if ($LASTEXITCODE -ne 0) { throw "Mass-spec plugin build failed ($LASTEXITCODE)" }
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mcp
    if ($LASTEXITCODE -ne 0) { throw "MCP build failed ($LASTEXITCODE)" }
}

$runId = [Guid]::NewGuid().ToString('N')
$reportRoot = Join-Path $repoRoot 'tmp\reader-parity\mzml'
$runRoot = Join-Path $reportRoot $runId
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$logRoot = Join-Path $repoRoot 'tmp\logs'
New-Item -ItemType Directory -Force -Path $runRoot, $projectRoot, $logRoot | Out-Null
$transcriptPath = Join-Path $logRoot "mzml-reader-parity-$runId.log"
$referenceJson = Join-Path $runRoot 'reference.json'
$publicJson = Join-Path $runRoot 'public-reader.json'
$reportJson = Join-Path $runRoot 'comparison.json'
$database = Join-Path $projectRoot "mzml-reader-parity-$runId.sf"
$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$python = Join-Path $repoRoot '.venv\Scripts\python.exe'
$decoder = Join-Path $repoRoot 'scripts\dev\cpp\reader_mzml_reference.py'
$comparator = Join-Path $repoRoot 'scripts\dev\cpp\compare_mzml_reader_parity.py'
$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH
$process = $null
$script:requestId = 2
$spectrumPointOperations = [System.Collections.Generic.List[object]]::new()

if (-not (Test-Path -LiteralPath $python -PathType Leaf)) { throw "Worktree Python environment is missing: $python" }
if (-not (Test-Path -LiteralPath $comparator -PathType Leaf)) { throw "mzML comparator is missing: $comparator" }
if ($Packaged) {
    $uri = $null
    if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$uri) -or
        $uri.Scheme -notin @('http', 'https') -or $uri.Host -notin @('127.0.0.1', 'localhost') -or
        $uri.Port -lt 8791 -or $uri.Port -gt 8890) {
        throw 'Packaged service endpoint must be local and use a worktree port from 8791 through 8890.'
    }
    $ServiceEndpoint = $uri.AbsoluteUri.TrimEnd('/')
    $executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
    $catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
} else {
    $executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
}

function Wait-MzmlWorkflow {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    $deadline = [DateTime]::UtcNow.AddMinutes(20)
    $lastState = ''
    $serviceCli = if ($Packaged) { Join-Path $packageRoot 'bin\streamfind.exe' } else { $null }
    do {
        if ($serviceCli) {
            $statusText = (& $serviceCli service status 2>&1 | Out-String)
            if ($LASTEXITCODE -ne 0) { throw "Could not read packaged service status: $statusText" }
            $activeMatch = [regex]::Match($statusText, 'Active workflows:\s*(\d+)')
            if (-not $activeMatch.Success) { throw "Packaged service status did not report active workflows: $statusText" }
            if ([int]$activeMatch.Groups[1].Value -gt 0) {
                $state = 'running'
                if ($lastState -ne 'running') { Write-Host '  mzML workflow state=running'; $lastState = 'running' }
                Start-Sleep -Milliseconds 1000
                if ([DateTime]::UtcNow -gt $deadline) { throw "Public mzML workflow timed out for $MzmlPath" }
                continue
            }
        } else {
            Start-Sleep -Milliseconds 500
        }
        $execution = Invoke-McpTool $Process $script:requestId 'get_workflow_execution' @{ project_path = $database }
        $script:requestId++
        $state = [string]$execution.state
        if ($state -ne $lastState) { Write-Host "  mzML workflow state=$state"; $lastState = $state }
        if ([DateTime]::UtcNow -gt $deadline) { throw "Public mzML workflow timed out for $MzmlPath" }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        $detail = $execution | ConvertTo-Json -Depth 12 -Compress
        throw "Public mzML workflow ended in state '$state': $detail"
    }
}

function Get-MzmlPublishedRows {
    param(
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$Port,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$Limit = 10000,
        [object[]]$Filters = @()
    )
    $found = @($Inventory | Where-Object { [string]$_.producer_instance -eq $Producer -and [string]$_.contract_id -eq $Port -and [string]$_.status -eq 'published' })
    if ($found.Count -ne 1) { throw "Expected one published mzML result for $Producer/$Port; got $($found.Count)." }
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $args = @{ project_path = $database; result_id = [string]$found[0].result_id; include_data = $true; columns = $Columns; limit = $Limit; offset = $offset }
        if ($Filters.Count -gt 0) { $args.filters = $Filters }
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' $args)
        $script:requestId++
        if ($page.Count -ne 1) { throw "Could not read mzML result $Producer/$Port at offset $offset." }
        foreach ($row in @($page[0].data)) { $rows.Add($row) }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)
    return ,$rows.ToArray()
}

function Write-MzmlChromatogramPages {
    param([object[]]$Inventory, [string]$Producer, [string]$OutputPath, [int]$Index)
    $found = @($Inventory | Where-Object { [string]$_.producer_instance -eq $Producer -and [string]$_.contract_id -eq 'chromatograms_result' -and [string]$_.status -eq 'published' })
    if ($found.Count -ne 1) { throw "Expected one published chromatogram point result from operation $Producer." }
    Set-Content -LiteralPath $OutputPath -Value '' -Encoding utf8
    $offset = 0
    do {
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' @{
            project_path = $database; result_id = [string]$found[0].result_id; include_data = $true
            columns = @('index', 'chromatogram_id', 'rt', 'raw_intensity', 'intensity')
            filters = @(@{ column = 'index'; operator = 'eq'; value = $Index }); limit = 10000; offset = $offset
        })
        $script:requestId++
        if ($page.Count -ne 1) { throw "Could not read mzML chromatogram index $Index at offset $offset." }
        $count = [int]$page[0].returned_rows
        if ($count -gt 0) { Add-Content -LiteralPath $OutputPath -Value (ConvertTo-Json -InputObject @($page[0].data) -Compress -Depth 8) -Encoding utf8 }
        if ($count -eq 0 -and $page[0].has_more) { throw "mzML chromatogram $Index returned an empty intermediate page." }
        $offset += $count
    } while ($page[0].has_more)
}

Start-Transcript -LiteralPath $transcriptPath | Out-Null
try {
    $decoderArgs = @($MzmlPath, '--output', $referenceJson)
    if ($SpectrumIndices.Trim()) { $decoderArgs += @('--spectrum-indices', ($selectedSpectrumIndices -join ',')) }
    & $python $decoder @decoderArgs
    if ($LASTEXITCODE -ne 0) { throw "Independent mzML decoding failed ($LASTEXITCODE)." }
    $reference = Get-Content -LiteralPath $referenceJson -Raw | ConvertFrom-Json
    $spectrumCount = [int]$reference.summary.number_spectra
    if ($selectedSpectrumIndices.Count -eq 0 -and $spectrumCount -gt 0) {
        throw 'Provide SpectrumIndices for an mzML containing spectra to keep array decoding bounded.'
    }
    if (@($selectedSpectrumIndices | Where-Object { $_ -ge $spectrumCount }).Count -gt 0) { throw 'A selected spectrum index is outside the mzML spectrum list.' }

    $env:STREAMFIND_CATALOGUE = $catalogue
    if ($Packaged) { $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint; $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH }
    else { $env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH }
    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process $script:requestId 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $script:requestId++

    $operations = [System.Collections.Generic.List[object]]::new()
    $connections = [System.Collections.Generic.List[object]]::new()
    $operations.Add(@{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($MzmlPath) }; inputs = @{}; position = @{} })
    $operations.Add(@{ id = 2; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = 2; target_port = 'spectra_headers_result' })
    $nextId = 3
    foreach ($index in $selectedSpectrumIndices) {
        $headerId = $nextId; $pointsId = $nextId + 1; $nextId += 2
        $operations.Add(@{ id = $headerId; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = @([int]$index) }; inputs = @{}; position = @{} })
        $operations.Add(@{ id = $pointsId; operation = 'mass_spec.base.get_raw_spectra'; parameters = @{ analysis_names = @(); indices = @([int]$index) }; inputs = @{}; position = @{} })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $headerId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = $headerId; target_port = 'spectra_headers_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $pointsId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = $headerId; source_port = 'spectra_headers_result'; target_operation = $pointsId; target_port = 'spectra_headers_result' })
        $spectrumPointOperations.Add(@{ index = [int]$index; producer = [string]$pointsId })
    }
    $chromHeadersId = $nextId; $chromPointsId = $nextId + 1
    $operations.Add(@{ id = $chromHeadersId; operation = 'mass_spec.chromatograms.get_chromatograms_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromHeadersId; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = $chromHeadersId; target_port = 'chromatograms_headers_result' })
    if ($reference.chromatograms.Count -gt 0) {
        $operations.Add(@{ id = $chromPointsId; operation = 'mass_spec.base.get_raw_chromatograms'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromPointsId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = $chromHeadersId; source_port = 'chromatograms_headers_result'; target_operation = $chromPointsId; target_port = 'chromatograms_headers_result' })
    }

    $workflow = @{ metadata = @{ name = 'Verify mzml reader parity'; description = 'Validate reader results against reference data.'; schema_version = 3; workflow_id = 'verify-mzml-reader-parity'; version = 1; definition_revision = 1 }; operations = @($operations.ToArray()); connections = @($connections.ToArray()) }
    $workflowInfo = Invoke-McpTool $process $script:requestId 'get_workflow' @{ project_path = $database }; $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $process $script:requestId 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null; $script:requestId++
    $validation = Invoke-McpTool $process $script:requestId 'validate_workflow' @{ project_path = $database; workflow = $workflow }; $script:requestId++
    if (-not $validation.valid) { throw "Public mzML workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)" }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null; $script:requestId++
    Wait-MzmlWorkflow $process

    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database }); $script:requestId++
    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null; $script:requestId++
    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database }); $script:requestId++

    $summary = Get-MzmlPublishedRows $inventory '1' 'analyses_result' @('analysis', 'file_name', 'file_path', 'file_dir', 'file_extension', 'format', 'type', 'time_stamp', 'number_spectra', 'number_chromatograms', 'number_spectra_binary_arrays', 'min_mz', 'max_mz', 'start_rt', 'end_rt', 'has_ion_mobility') 10
    $spectrumHeaders = Get-MzmlPublishedRows $inventory '1' 'spectra_headers_result' @('analysis', 'index', 'scan', 'array_length', 'level', 'mode', 'polarity', 'lowmz', 'highmz', 'bpmz', 'bpint', 'tic', 'rt', 'mobility', 'precursor_scan', 'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz', 'precursor_intensity', 'precursor_charge', 'activation_ce')
    $chromatogramHeaders = Get-MzmlPublishedRows $inventory '1' 'chromatograms_headers_result' @('analysis', 'index', 'chromatogram_id', 'array_length', 'polarity', 'precursor_mz', 'activation_ce', 'product_mz', 'signal_type', 'chromatogram_type', 'detector', 'channel', 'units', 'start_time', 'end_time')
    $spectrumPoints = [ordered]@{}
    foreach ($operation in $spectrumPointOperations) {
        $spectrumPoints[[string]$operation.index] = Get-MzmlPublishedRows $inventory ([string]$operation.producer) 'spectra_result' @('analysis', 'rt', 'mz', 'intensity')
    }
    $chromPointFiles = [ordered]@{}
    if ($reference.chromatograms.Count -gt 0) {
        foreach ($header in $chromatogramHeaders) {
            $path = Join-Path $runRoot "chromatogram-points-$([int]$header.index).jsonl"
            Write-MzmlChromatogramPages $inventory ([string]$chromPointsId) $path ([int]$header.index)
            $chromPointFiles[[string]$header.index] = $path
        }
    }
    $publicReport = [ordered]@{
        source_path = $MzmlPath; reference_path = $referenceJson
        project_reopen = @{ verified = $true; summary_rows = $summary.Count; spectrum_header_rows = $spectrumHeaders.Count; chromatogram_header_rows = $chromatogramHeaders.Count }
        summary = @($summary); spectra_headers = @($spectrumHeaders); spectra_points = $spectrumPoints
        chromatogram_headers = @($chromatogramHeaders); chromatogram_point_files = $chromPointFiles
    }
    $publicReport | ConvertTo-Json -Depth 16 | Set-Content -LiteralPath $publicJson -Encoding utf8
    & $python $comparator --reference $referenceJson --public $publicJson --output $reportJson
    if ($LASTEXITCODE -ne 0) { throw "Independent/public mzML parity failed ($LASTEXITCODE). Report: $reportJson" }
    $comparison = Get-Content -LiteralPath $reportJson -Raw | ConvertFrom-Json
    Write-Host "mzML public-reader parity passed=$($comparison.passed); spectra=$($comparison.counts.spectra); chromatograms=$($comparison.counts.chromatograms); compared spectrum points=$($comparison.counts.selected_spectrum_points); chromatogram points=$($comparison.counts.chromatogram_points)."
    Write-Host "  Project reopen evidence: $($publicReport.project_reopen | ConvertTo-Json -Compress)"
    Write-Host "  Report: $reportJson"
} finally {
    if ($null -ne $process) {
        try { if (-not $process.HasExited -and (Test-Path -LiteralPath $database)) { Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null } } catch { Write-Warning "Could not close mzML project: $($_.Exception.Message)" }
        Stop-StreamfindMcp $process
    }
    foreach ($target in @($database, [System.IO.Path]::ChangeExtension($database, '.data'))) {
        if (Test-Path -LiteralPath $target) {
            $resolvedTarget = [IO.Path]::GetFullPath($target)
            $resolvedProjects = [IO.Path]::GetFullPath($projectRoot).TrimEnd('\') + '\'
            if (-not $resolvedTarget.StartsWith($resolvedProjects, [StringComparison]::OrdinalIgnoreCase)) {
                throw "Refusing to remove generated project output outside this worktree's tmp/projects: $resolvedTarget"
            }
            Remove-Item -LiteralPath $resolvedTarget -Recurse -Force
        }
    }
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    $env:PATH = $previousPath
    Stop-Transcript | Out-Null
}
