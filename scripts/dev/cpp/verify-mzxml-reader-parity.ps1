[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$MzxmlPath,
    [string]$SpectrumIndices = '',
    [switch]$Packaged,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$MzxmlPath = (Resolve-Path -LiteralPath $MzxmlPath -ErrorAction Stop).Path
if ([IO.Path]::GetExtension($MzxmlPath) -ine '.mzXML') { throw "Expected an mzXML input: $MzxmlPath" }
try {
    $selectedIndices = @($SpectrumIndices -split '[,; ]+' | Where-Object { $_ } | ForEach-Object { [int]::Parse($_) })
} catch {
    throw "SpectrumIndices must be comma-, semicolon-, or space-separated integers: $SpectrumIndices"
}
if (@($selectedIndices | Where-Object { $_ -lt 0 }).Count -gt 0) {
    throw 'Spectrum indices must be non-negative.'
}
if ($selectedIndices.Count -gt 0 -and @($selectedIndices | Select-Object -Unique).Count -ne $selectedIndices.Count) {
    throw 'SpectrumIndices must not contain duplicates.'
}

if (-not $SkipBuild) {
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mass_spec_plugin
    if ($LASTEXITCODE -ne 0) { throw "Mass-spec plugin build failed ($LASTEXITCODE)" }
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mcp
    if ($LASTEXITCODE -ne 0) { throw "MCP build failed ($LASTEXITCODE)" }
}

$runId = [Guid]::NewGuid().ToString('N')
$runRoot = Join-Path $repoRoot "tmp\reader-parity\mzxml\$runId"
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$logRoot = Join-Path $repoRoot 'tmp\logs'
New-Item -ItemType Directory -Force -Path $runRoot, $projectRoot, $logRoot | Out-Null
$transcriptPath = Join-Path $logRoot "mzxml-reader-parity-$runId.log"
$referenceJson = Join-Path $runRoot 'reference.json'
$publicJson = Join-Path $runRoot 'public-reader.json'
$reportJson = Join-Path $runRoot 'comparison.json'
$database = Join-Path $projectRoot "mzxml-reader-parity-$runId.sf"
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$python = Join-Path $repoRoot '.venv\Scripts\python.exe'
$decoder = Join-Path $repoRoot 'scripts\dev\cpp\reader_mzxml_reference.py'
$comparator = Join-Path $repoRoot 'scripts\dev\cpp\compare_mzml_reader_parity.py'
$catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH
$process = $null
$script:requestId = 2

if (-not (Test-Path -LiteralPath $python -PathType Leaf)) { throw "Worktree Python environment is missing: $python" }
if (-not (Test-Path -LiteralPath $decoder -PathType Leaf) -or -not (Test-Path -LiteralPath $comparator -PathType Leaf)) {
    throw 'The mzXML reference decoder or comparator is missing.'
}
if (-not $Packaged) { throw 'Use -Packaged to run the reader check through this worktree package.' }
$uri = $null
if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$uri) -or
    $uri.Scheme -notin @('http', 'https') -or $uri.Host -notin @('127.0.0.1', 'localhost') -or
    $uri.Port -lt 8791 -or $uri.Port -gt 8890) {
    throw 'Packaged service endpoint must be local and use a worktree port from 8791 through 8890.'
}
$ServiceEndpoint = $uri.AbsoluteUri.TrimEnd('/')
$executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) { throw "Worktree packaged MCP is missing: $executable" }

function Wait-MzxmlWorkflow {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    $serviceCli = Join-Path $packageRoot 'bin\streamfind.exe'
    $deadline = [DateTime]::UtcNow.AddMinutes(20)
    $lastState = ''
    do {
        $statusText = (& $serviceCli service status 2>&1 | Out-String)
        if ($LASTEXITCODE -ne 0) { throw "Could not read packaged service status: $statusText" }
        $activeMatch = [regex]::Match($statusText, 'Active workflows:\s*(\d+)')
        if (-not $activeMatch.Success) { throw "Packaged service status did not report active workflows: $statusText" }
        if ([int]$activeMatch.Groups[1].Value -gt 0) {
            if ($lastState -ne 'running') { Write-Host '  mzXML workflow state=running'; $lastState = 'running' }
            Start-Sleep -Milliseconds 1000
        } else {
            $execution = Invoke-McpTool $Process $script:requestId 'get_workflow_execution' @{ project_path = $database }
            $script:requestId++
            $state = [string]$execution.state
            if ($state -ne $lastState) { Write-Host "  mzXML workflow state=$state"; $lastState = $state }
            if ($state -notin @('queued', 'running', 'cancelling')) {
                if ($state -ne 'completed') {
                    throw "Public mzXML workflow ended in state '$state': $($execution | ConvertTo-Json -Depth 12 -Compress)"
                }
                break
            }
        }
        if ([DateTime]::UtcNow -gt $deadline) { throw "Public mzXML workflow timed out for $MzxmlPath" }
    } while ($true)
}

function Get-PublishedRows {
    param(
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$Port,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$Limit = 10000
    )
    $found = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $Producer -and
            [string]$_.contract_id -eq $Port -and
            [string]$_.status -eq 'published'
        })
    if ($found.Count -ne 1) { throw "Expected one published mzXML result for $Producer/$Port; got $($found.Count)." }
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' @{
            project_path = $database; result_id = [string]$found[0].result_id
            include_data = $true; columns = $Columns; limit = $Limit; offset = $offset
        })
        $script:requestId++
        if ($page.Count -ne 1) { throw "Could not read mzXML result $Producer/$Port at offset $offset." }
        foreach ($row in @($page[0].data)) { $rows.Add($row) }
        $offset += [int]$page[0].returned_rows
        if ($page[0].returned_rows -eq 0 -and $page[0].has_more) { throw "mzXML result $Producer/$Port returned an empty intermediate page." }
    } while ($page[0].has_more)
    return ,$rows.ToArray()
}

Start-Transcript -LiteralPath $transcriptPath | Out-Null
try {
    $decoderArgs = @($MzxmlPath, '--output', $referenceJson)
    if ($selectedIndices.Count -gt 0) { $decoderArgs += @('--spectrum-indices', ($selectedIndices -join ',')) }
    & $python $decoder @decoderArgs
    if ($LASTEXITCODE -ne 0) { throw "Independent mzXML decoding failed ($LASTEXITCODE)." }
    $reference = Get-Content -LiteralPath $referenceJson -Raw | ConvertFrom-Json
    $spectrumCount = [int]$reference.summary.number_spectra
    $selectedIndices = @($reference.spectrum_arrays_decoded_indices | ForEach-Object { [int]$_ })
    if ($selectedIndices.Count -eq 0) { throw 'mzXML input contains no spectra to validate.' }
    if (@($selectedIndices | Where-Object { $_ -ge $spectrumCount }).Count -gt 0) { throw 'A selected spectrum index is outside the mzXML scan list.' }

    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $env:STREAMFIND_CATALOGUE = $catalogue
    $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process $script:requestId 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $script:requestId++

    $operations = [System.Collections.Generic.List[object]]::new()
    $connections = [System.Collections.Generic.List[object]]::new()
    $operations.Add(@{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($MzxmlPath) }; inputs = @{}; position = @{} })
    $operations.Add(@{ id = 2; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = 2; target_port = 'spectra_headers_result' })
    $nextId = 3
    $selectedOperations = [System.Collections.Generic.List[object]]::new()
    foreach ($index in $selectedIndices) {
        $headerId = $nextId; $pointsId = $nextId + 1; $nextId += 2
        $operations.Add(@{ id = $headerId; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = @([int]$index) }; inputs = @{}; position = @{} })
        $operations.Add(@{ id = $pointsId; operation = 'mass_spec.base.get_raw_spectra'; parameters = @{ analysis_names = @(); indices = @([int]$index); levels = @(); min_intensity_ms1 = 0.0; min_intensity_ms2 = 0.0 }; inputs = @{}; position = @{} })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $headerId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = $headerId; target_port = 'spectra_headers_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $pointsId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = $headerId; source_port = 'spectra_headers_result'; target_operation = $pointsId; target_port = 'spectra_headers_result' })
        $selectedOperations.Add(@{ index = [int]$index; header = [string]$headerId; points = [string]$pointsId })
    }
    $chromHeadersId = $nextId; $chromPointsId = $nextId + 1
    $operations.Add(@{ id = $chromHeadersId; operation = 'mass_spec.chromatograms.get_chromatograms_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
    $operations.Add(@{ id = $chromPointsId; operation = 'mass_spec.base.get_raw_chromatograms'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromHeadersId; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = $chromHeadersId; target_port = 'chromatograms_headers_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromPointsId; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = $chromHeadersId; source_port = 'chromatograms_headers_result'; target_operation = $chromPointsId; target_port = 'chromatograms_headers_result' })

    $workflow = @{ metadata = @{ name = 'Verify mzxml reader parity'; description = 'Validate reader results against reference data.'; schema_version = 3; workflow_id = 'verify-mzxml-reader-parity'; version = 1; definition_revision = 1 }; operations = @($operations.ToArray()); connections = @($connections.ToArray()) }
    $workflowInfo = Invoke-McpTool $process $script:requestId 'get_workflow' @{ project_path = $database }; $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $process $script:requestId 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null; $script:requestId++
    $validation = Invoke-McpTool $process $script:requestId 'validate_workflow' @{ project_path = $database; workflow = $workflow }; $script:requestId++
    if (-not $validation.valid) { throw "Public mzXML workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)" }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null; $script:requestId++
    Wait-MzxmlWorkflow $process

    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database }); $script:requestId++
    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null; $script:requestId++
    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database }); $script:requestId++

    $summary = Get-PublishedRows $inventory '1' 'analyses_result' @('analysis', 'analysis_index', 'source_analysis_number', 'file_name', 'file_path', 'file_dir', 'file_extension', 'format', 'type', 'time_stamp', 'number_spectra', 'number_chromatograms', 'number_spectra_binary_arrays', 'min_mz', 'max_mz', 'start_rt', 'end_rt', 'has_ion_mobility') 10
    $spectrumHeaders = Get-PublishedRows $inventory '2' 'spectra_headers_result' @('analysis', 'index', 'scan', 'array_length', 'level', 'mode', 'polarity', 'lowmz', 'highmz', 'bpmz', 'bpint', 'tic', 'rt', 'mobility', 'precursor_scan', 'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz', 'precursor_intensity', 'precursor_charge', 'activation_ce')
    $chromatogramHeaders = Get-PublishedRows $inventory ([string]$chromHeadersId) 'chromatograms_headers_result' @('analysis', 'index', 'chromatogram_id', 'array_length', 'polarity', 'precursor_mz', 'activation_ce', 'product_mz', 'signal_type', 'chromatogram_type', 'detector', 'channel', 'units', 'start_time', 'end_time')
    $chromatogramPoints = Get-PublishedRows $inventory ([string]$chromPointsId) 'chromatograms_result' @('analysis', 'index', 'rt', 'raw_intensity')
    if ($summary.Count -ne 1 -or $spectrumHeaders.Count -ne $spectrumCount) { throw 'Public mzXML summary or full spectrum header count differs from the reference.' }
    if ([int]$summary[0].analysis_index -ne 0 -or $null -ne $summary[0].source_analysis_number) {
        throw 'The single-analysis mzXML catalogue must use index zero and a null source_analysis_number.'
    }
    if ([int]$summary[0].number_chromatograms -ne 0 -or $chromatogramHeaders.Count -ne 0 -or $chromatogramPoints.Count -ne 0) {
        throw 'mzXML must not publish chromatograms for this spectrum-only input.'
    }

    $spectrumPoints = [ordered]@{}
    foreach ($selected in $selectedOperations) {
        $selectedHeaders = Get-PublishedRows $inventory $selected.header 'spectra_headers_result' @('index', 'scan', 'array_length', 'level', 'mode', 'polarity', 'lowmz', 'highmz', 'bpmz', 'bpint', 'tic', 'rt', 'mobility', 'precursor_scan', 'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz', 'precursor_intensity', 'precursor_charge', 'activation_ce') 10
        $points = Get-PublishedRows $inventory $selected.points 'spectra_result' @('analysis', 'rt', 'mz', 'intensity')
        if ($selectedHeaders.Count -ne 1 -or $points.Count -ne [int]$selectedHeaders[0].array_length) {
            $headerLength = if ($selectedHeaders.Count -eq 1) { [string]$selectedHeaders[0].array_length } else { 'missing' }
            @{ index = [int]$selected.index; headers = @($selectedHeaders); point_count = $points.Count; sample_points = @($points | Select-Object -First 5) } |
                ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $runRoot "selected-$($selected.index)-diagnostic.json") -Encoding utf8
            throw "Selected mzXML spectrum $($selected.index) header and point counts do not align: headerRows=$($selectedHeaders.Count), declaredPoints=$headerLength, returnedPoints=$($points.Count)."
        }
        $spectrumPoints[[string]$selected.index] = @($points)
    }

    $publicReport = [ordered]@{
        source_path = $MzxmlPath
        project_reopen = @{ verified = $true; summary_rows = $summary.Count; analysis_index = [int]$summary[0].analysis_index; source_analysis_number = $summary[0].source_analysis_number; spectrum_header_rows = $spectrumHeaders.Count; chromatogram_header_rows = $chromatogramHeaders.Count }
        summary = @($summary); spectra_headers = @($spectrumHeaders); spectra_points = $spectrumPoints
        chromatogram_headers = @($chromatogramHeaders); chromatogram_point_files = @{}
    }
    $publicReport | ConvertTo-Json -Depth 18 | Set-Content -LiteralPath $publicJson -Encoding utf8
    & $python $comparator --reference $referenceJson --public $publicJson --output $reportJson
    if ($LASTEXITCODE -ne 0) { throw "Independent/public mzXML parity failed ($LASTEXITCODE). Report: $reportJson" }
    $comparison = Get-Content -LiteralPath $reportJson -Raw | ConvertFrom-Json
    Write-Host "mzXML public-reader parity passed=$($comparison.passed); spectra=$($comparison.counts.spectra); selected spectrum points=$($comparison.counts.selected_spectrum_points); chromatograms=$($comparison.counts.chromatograms)."
    Write-Host "  Project reopen evidence: $($publicReport.project_reopen | ConvertTo-Json -Compress)"
    Write-Host "  Report: $reportJson"
} finally {
    if ($null -ne $process) {
        try { if (-not $process.HasExited -and (Test-Path -LiteralPath $database)) { Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null } } catch { Write-Warning "Could not close mzXML project: $($_.Exception.Message)" }
        Stop-StreamfindMcp $process
    }
    if (Test-Path -LiteralPath $database) { Remove-Item -Force -Recurse -LiteralPath $database -ErrorAction SilentlyContinue }
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    $env:PATH = $previousPath
    Stop-Transcript | Out-Null
}
