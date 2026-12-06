[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$SourcePath,
    [Parameter(Mandatory = $true)][string]$MzmlReference,
    [Parameter(Mandatory = $true)][string]$SpectrumIndices,
    [switch]$SelectedMzmlSpectrumArrays,
    [switch]$Packaged,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$SourcePath = (Resolve-Path -LiteralPath $SourcePath -ErrorAction Stop).Path
$MzmlReference = (Resolve-Path -LiteralPath $MzmlReference -ErrorAction Stop).Path
if ([IO.Path]::GetExtension($SourcePath) -ine '.d') {
    throw "Expected a Bruker .d acquisition directory: $SourcePath"
}
try {
    $selectedSpectrumIndices = @($SpectrumIndices -split '[,; ]+' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | ForEach-Object { [int]::Parse($_) })
} catch {
    throw "SpectrumIndices must be a comma-, semicolon-, or space-separated list of integers: $SpectrumIndices"
}
if ($selectedSpectrumIndices.Count -eq 0 -or @($selectedSpectrumIndices | Where-Object { $_ -lt 0 }).Count -gt 0) {
    throw 'Provide one or more non-negative spectrum indices to compare.'
}

if (-not $SkipBuild) {
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mass_spec_plugin
    if ($LASTEXITCODE -ne 0) { throw "Mass-spec plugin build failed ($LASTEXITCODE)" }
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mcp
    if ($LASTEXITCODE -ne 0) { throw "MCP build failed ($LASTEXITCODE)" }
}

$runId = [Guid]::NewGuid().ToString('N')
$reportRoot = Join-Path $repoRoot 'tmp\reader-parity\bruker'
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$logRoot = Join-Path $repoRoot 'tmp\logs'
$runRoot = Join-Path $reportRoot $runId
New-Item -ItemType Directory -Force -Path $runRoot, $projectRoot, $logRoot | Out-Null
$transcriptPath = Join-Path $logRoot "bruker-reader-parity-$runId.log"
$referenceJson = Join-Path $runRoot 'mzml-reference.json'
$publicJson = Join-Path $runRoot 'public-reader.json'
$summaryJson = Join-Path $runRoot 'comparison.json'
$database = Join-Path $projectRoot "bruker-reader-parity-$runId.sf"
$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$python = Join-Path $repoRoot '.venv\Scripts\python.exe'
$referenceDecoder = Join-Path $repoRoot 'scripts\dev\cpp\reader_mzml_reference.py'
$comparator = Join-Path $repoRoot 'scripts\dev\cpp\compare_bruker_reader_parity.py'
$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousServiceEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH
$serviceUri = $null
if ($Packaged) {
    if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$serviceUri) -or
        $serviceUri.Scheme -notin @('http', 'https') -or
        $serviceUri.Host -notin @('127.0.0.1', 'localhost') -or
        $serviceUri.Port -lt 8791 -or $serviceUri.Port -gt 8890) {
        throw 'The packaged service endpoint must be local and use a worktree port from 8791 through 8890.'
    }
    $ServiceEndpoint = $serviceUri.AbsoluteUri.TrimEnd('/')
    $executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
    $catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
    foreach ($requiredPath in @($executable, $catalogue)) {
        if (-not (Test-Path -LiteralPath $requiredPath -PathType Leaf)) {
            throw "Required packaged reader file is missing: $requiredPath"
        }
    }
} else {
    $executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
}
$process = $null
$script:requestId = 2
$spectrumPointOperations = [System.Collections.Generic.List[object]]::new()

function Wait-ReaderWorkflow {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    $deadline = [DateTime]::UtcNow.AddMinutes(30)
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
                if ($state -ne $lastState) { Write-Host "  Bruker workflow state=$state"; $lastState = $state }
                Start-Sleep -Milliseconds 1000
                if ([DateTime]::UtcNow -gt $deadline) { throw "Public Bruker reader workflow timed out for $SourcePath" }
                continue
            }
        } else {
            Start-Sleep -Milliseconds 500
        }
        $execution = Invoke-McpTool $Process $script:requestId 'get_workflow_execution' @{
            project_path = $database
        }
        $script:requestId++
        $state = [string]$execution.state
        if ($state -ne $lastState) {
            Write-Host "  Bruker workflow state=$state"
            $lastState = $state
        }
        if ([DateTime]::UtcNow -gt $deadline) {
            throw "Public Bruker reader workflow timed out for $SourcePath"
        }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        throw "Public Bruker reader workflow ended in state '$state': $($execution | ConvertTo-Json -Depth 8 -Compress)"
    }
}

function Get-PublishedRows {
    param(
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$OutputPort,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$Limit = 10000
    )
    $matches = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $Producer -and
            [string]$_.contract_id -eq $OutputPort -and
            [string]$_.status -eq 'published'
        })
    if ($matches.Count -ne 1) {
        throw "Expected one published result for operation $Producer output $OutputPort; found $($matches.Count)."
    }
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' @{
                project_path = $database
                result_id = [string]$matches[0].result_id
                include_data = $true
                columns = $Columns
                limit = $Limit
                offset = $offset
            })
        $script:requestId++
        if ($page.Count -ne 1) {
            throw "Could not read published result for operation $Producer output $OutputPort at offset $offset."
        }
        if ($page[0].returned_rows -gt 0 -and $null -eq $page[0].data) {
            throw "Published result for operation $Producer output $OutputPort had no data at offset $offset."
        }
        foreach ($row in @($page[0].data)) { $rows.Add($row) }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)
    return ,$rows.ToArray()
}

function Write-PublishedRowsPages {
    param(
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$OutputPort,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [Parameter(Mandatory = $true)][string]$OutputPath,
        [Parameter(Mandatory = $true)][int]$ChromatogramIndex,
        [int]$Limit = 10000
    )
    $matches = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $Producer -and
            [string]$_.contract_id -eq $OutputPort -and
            [string]$_.status -eq 'published'
        })
    if ($matches.Count -ne 1) {
        throw "Expected one published result for operation $Producer output $OutputPort; found $($matches.Count)."
    }
    Set-Content -LiteralPath $OutputPath -Value '' -Encoding utf8
    $offset = 0
    do {
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' @{
                project_path = $database
                result_id = [string]$matches[0].result_id
                include_data = $true
                columns = $Columns
                filters = @(@{ column = 'index'; operator = 'eq'; value = $ChromatogramIndex })
                limit = $Limit
                offset = $offset
            })
        $script:requestId++
        if ($page.Count -ne 1) {
            throw "Could not read chromatogram $ChromatogramIndex points at offset $offset."
        }
        $returnedRows = [int]$page[0].returned_rows
        if ($returnedRows -gt 0 -and $null -eq $page[0].data) {
            throw "Chromatogram $ChromatogramIndex had no point data at offset $offset."
        }
        if ($returnedRows -gt 0) {
            $pageJson = ConvertTo-Json -InputObject @($page[0].data) -Compress -Depth 10
            Add-Content -LiteralPath $OutputPath -Value $pageJson -Encoding utf8
        }
        if ($returnedRows -eq 0 -and $page[0].has_more) {
            throw "Chromatogram $ChromatogramIndex returned an empty page before completion."
        }
        $offset += $returnedRows
    } while ($page[0].has_more)
    return [long]$offset
}

Start-Transcript -LiteralPath $transcriptPath | Out-Null
try {
    $decoderArguments = @($MzmlReference, '--output', $referenceJson)
    if ($SelectedMzmlSpectrumArrays) {
        $decoderArguments += @('--spectrum-indices', ($selectedSpectrumIndices -join ','))
        Write-Host "Decoding mzML headers and selected arrays only: $($selectedSpectrumIndices -join ',')"
    }
    & $python $referenceDecoder @decoderArguments
    if ($LASTEXITCODE -ne 0) { throw "Independent mzML decoding failed ($LASTEXITCODE)" }

    $env:STREAMFIND_CATALOGUE = $catalogue
    if ($Packaged) {
        $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
        $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
    } else {
        $env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH
    }
    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null

    Invoke-McpTool $process $script:requestId 'create' @{
        project_path = $database
        plugin = 'mass_spec'
    } | Out-Null
    $script:requestId++

    $operations = [System.Collections.Generic.List[object]]::new()
    $connections = [System.Collections.Generic.List[object]]::new()
    $operations.Add(@{
            id = 1
            operation = 'mass_spec.base.read_mass_spec_files'
            parameters = @{ source_paths = @($SourcePath) }
            inputs = @{}
            position = @{}
        })
    $nextId = 2
    foreach ($spectrumIndex in $selectedSpectrumIndices) {
        $headerId = $nextId
        $pointsId = $nextId + 1
        $nextId += 2
        $operations.Add(@{
                id = $headerId
                operation = 'mass_spec.base.get_spectra_headers'
                parameters = @{ analysis_names = @(); indices = @($spectrumIndex) }
                inputs = @{}
                position = @{}
            })
        $operations.Add(@{
                id = $pointsId
                operation = 'mass_spec.base.get_raw_spectra'
            parameters = @{
                analysis_names = @()
                indices = @($spectrumIndex)
                min_intensity_ms1 = 0.0
                min_intensity_ms2 = 0.0
            }
                inputs = @{}
                position = @{}
            })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $headerId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = $headerId; target_port = 'spectra_headers_result' })
        $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $pointsId; target_port = 'analyses_result' })
        $connections.Add(@{ source_operation = $headerId; source_port = 'spectra_headers_result'; target_operation = $pointsId; target_port = 'spectra_headers_result' })
        $spectrumPointOperations.Add(@{ index = $spectrumIndex; producer = [string]$pointsId })
    }

    $chromHeadersId = $nextId
    $chromPointsId = $nextId + 1
    $operations.Add(@{
            id = $chromHeadersId
            operation = 'mass_spec.chromatograms.get_chromatograms_headers'
            parameters = @{ analysis_names = @(); indices = @() }
            inputs = @{}
            position = @{}
        })
    $operations.Add(@{
            id = $chromPointsId
            operation = 'mass_spec.base.get_raw_chromatograms'
            parameters = @{ analysis_names = @(); indices = @() }
            inputs = @{}
            position = @{}
        })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromHeadersId; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = $chromHeadersId; target_port = 'chromatograms_headers_result' })
    $connections.Add(@{ source_operation = 1; source_port = 'analyses_result'; target_operation = $chromPointsId; target_port = 'analyses_result' })
    $connections.Add(@{ source_operation = $chromHeadersId; source_port = 'chromatograms_headers_result'; target_operation = $chromPointsId; target_port = 'chromatograms_headers_result' })

    $workflow = @{
        metadata = @{
            name = 'Verify bruker reader parity'
            description = 'Run the streamfind development workflow for verify bruker reader parity.'
            schema_version = 3
            workflow_id = 'verify-bruker-reader-parity'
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
        throw "Bruker public-reader workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)"
    }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null
    $script:requestId++
    Wait-ReaderWorkflow $process

    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    $required = @(
        @{ producer = '1'; port = 'analyses_result' },
        @{ producer = '1'; port = 'spectra_headers_result' },
        @{ producer = '1'; port = 'chromatograms_headers_result' },
        @{ producer = [string]$chromHeadersId; port = 'chromatograms_headers_result' },
        @{ producer = [string]$chromPointsId; port = 'chromatograms_result' }
    )
    foreach ($operation in $spectrumPointOperations) {
        $required += @{ producer = [string]$operation.producer; port = 'spectra_result' }
    }
    foreach ($result in $required) {
        $found = @($inventory | Where-Object {
                [string]$_.producer_instance -eq $result.producer -and
                [string]$_.contract_id -eq $result.port -and
                [string]$_.status -eq 'published'
            })
        if ($found.Count -ne 1) { throw "Missing public Bruker result $($result.producer)/$($result.port)." }
    }

    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
    $script:requestId++
    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++

    $summary = Get-PublishedRows $inventory '1' 'analyses_result' @(
        'analysis', 'file_path', 'format', 'number_spectra', 'number_chromatograms', 'start_rt', 'end_rt'
    ) 10
    $spectrumHeaders = Get-PublishedRows $inventory '1' 'spectra_headers_result' @(
        'analysis', 'index', 'scan', 'array_length', 'level', 'mode', 'polarity', 'lowmz', 'highmz',
        'bpmz', 'bpint', 'tic', 'rt', 'mobility', 'window_mz', 'window_mzlow', 'window_mzhigh',
        'precursor_mz', 'precursor_intensity', 'precursor_charge', 'activation_ce'
    )
    $chromatogramHeaders = Get-PublishedRows $inventory '1' 'chromatograms_headers_result' @(
        'analysis', 'index', 'chromatogram_id', 'array_length', 'polarity', 'precursor_mz', 'activation_ce',
        'product_mz', 'signal_type', 'chromatogram_type', 'detector', 'channel', 'units', 'wavelength_nm',
        'interval_ms', 'start_time', 'end_time', 'intensity_multiplier'
    )
    $nonMassSpectrometryHeaders = @($chromatogramHeaders | Where-Object {
            [string]$_.signal_type -in @('UV', 'Analog')
        })
    if ($nonMassSpectrometryHeaders.Count -eq 0) {
        throw 'Bruker source did not provide a UV or analog chromatogram to verify nullable transition metadata.'
    }
    $invalidTransitionMetadata = @($nonMassSpectrometryHeaders | Where-Object {
            $null -ne $_.precursor_mz -or $null -ne $_.product_mz
        })
    if ($invalidTransitionMetadata.Count -gt 0) {
        $badIds = @($invalidTransitionMetadata | ForEach-Object { [string]$_.chromatogram_id }) -join ', '
        throw "Bruker UV/analog chromatograms must persist unavailable precursor_mz and product_mz as null; non-null metadata found for: $badIds"
    }
    Write-Host "  Verified null precursor_mz and product_mz on $($nonMassSpectrometryHeaders.Count) persisted UV/analog headers."
    $chromatogramPointFiles = [ordered]@{}
    $chromatogramPointRowCounts = [ordered]@{}
    foreach ($header in $chromatogramHeaders) {
        $index = [int]$header.index
        $pointPath = Join-Path $runRoot "chromatogram-points-$index.jsonl"
        $chromatogramPointRowCounts[[string]$index] = [long](Write-PublishedRowsPages $inventory ([string]$chromPointsId) 'chromatograms_result' @(
        'analysis', 'index', 'chromatogram_id', 'signal_type', 'chromatogram_type', 'detector', 'channel',
        'wavelength_nm', 'units', 'rt', 'raw_intensity', 'intensity'
        ) $pointPath $index)
        $chromatogramPointFiles[[string]$index] = $pointPath
        Write-Host "  Captured public Bruker chromatogram $index ($($header.chromatogram_id))"
    }
    $spectrumPoints = [ordered]@{}
    foreach ($operation in $spectrumPointOperations) {
        $spectrumPoints[[string]$operation.index] = Get-PublishedRows $inventory ([string]$operation.producer) 'spectra_result' @(
                'analysis', 'replicate', 'name', 'polarity', 'level', 'pre_mz', 'pre_mzlow', 'pre_mzhigh',
                'pre_ce', 'rt', 'mobility', 'mz', 'intensity'
            )
    }

    $expectedChromatogramPointCount = 0L
    foreach ($header in $chromatogramHeaders) {
        $expectedChromatogramPointCount += [long]$header.array_length
    }
    $reopenedChromatogramPointCount = 0L
    foreach ($rowCount in $chromatogramPointRowCounts.Values) {
        $reopenedChromatogramPointCount += [long]$rowCount
    }
    $expectedSelectedSpectrumPointCount = 0L
    foreach ($header in $spectrumHeaders) {
        if ($selectedSpectrumIndices -contains [int]$header.index) {
            $expectedSelectedSpectrumPointCount += [long]$header.array_length
        }
    }
    $reopenedSelectedSpectrumPointCount = 0L
    foreach ($points in $spectrumPoints.Values) {
        $reopenedSelectedSpectrumPointCount += @($points).Count
    }
    $expectedSpectrumHeaderCount = if ($summary.Count -eq 1) { [int]$summary[0].number_spectra } else { -1 }
    $expectedChromatogramHeaderCount = if ($summary.Count -eq 1) { [int]$summary[0].number_chromatograms } else { -1 }
    if ($summary.Count -ne 1 -or
        $spectrumHeaders.Count -ne $expectedSpectrumHeaderCount -or
        $chromatogramHeaders.Count -ne $expectedChromatogramHeaderCount -or
        $reopenedChromatogramPointCount -ne $expectedChromatogramPointCount -or
        $reopenedSelectedSpectrumPointCount -ne $expectedSelectedSpectrumPointCount) {
        throw "Bruker persisted outputs changed after project reopen: summary=$($summary.Count), spectrum_headers=$($spectrumHeaders.Count)/$expectedSpectrumHeaderCount, chromatogram_headers=$($chromatogramHeaders.Count)/$expectedChromatogramHeaderCount, chromatogram_points=$reopenedChromatogramPointCount/$expectedChromatogramPointCount, selected_spectrum_points=$reopenedSelectedSpectrumPointCount/$expectedSelectedSpectrumPointCount."
    }
    $projectReopenEvidence = [ordered]@{
        verified = $true
        summary_rows = $summary.Count
        spectrum_header_rows = $spectrumHeaders.Count
        selected_spectrum_point_rows = $reopenedSelectedSpectrumPointCount
        chromatogram_header_rows = $chromatogramHeaders.Count
        uv_analog_null_transition_rows = $nonMassSpectrometryHeaders.Count
        chromatogram_point_rows = $reopenedChromatogramPointCount
    }
    Write-Host "  Project close/reopen preserved $($projectReopenEvidence.summary_rows) summary row, $($projectReopenEvidence.spectrum_header_rows) spectrum headers, $($projectReopenEvidence.selected_spectrum_point_rows) selected spectrum points, $($projectReopenEvidence.chromatogram_header_rows) chromatogram headers, and $($projectReopenEvidence.chromatogram_point_rows) chromatogram points."

    $publicReport = [ordered]@{
        source_path = $SourcePath
        mzml_reference = $MzmlReference
        project_reopen = $projectReopenEvidence
        selected_spectrum_indices = @($selectedSpectrumIndices)
        summary = @($summary)
        spectra_headers = @($spectrumHeaders)
        spectra_points = $spectrumPoints
        chromatogram_headers = @($chromatogramHeaders)
        uv_analog_null_transition_rows = $nonMassSpectrometryHeaders.Count
        chromatogram_point_files = $chromatogramPointFiles
    }
    $publicReport | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $publicJson -Encoding utf8
    & $python $comparator --source $SourcePath --reference $referenceJson --public $publicJson --output $summaryJson
    $comparisonExitCode = $LASTEXITCODE
    if (Test-Path -LiteralPath $summaryJson -PathType Leaf) {
        $comparison = Get-Content -LiteralPath $summaryJson -Raw | ConvertFrom-Json
        Write-Host "  Bruker public-reader integrity passed=$($comparison.passed); spectra=$($comparison.checks.spectra_count.public); chromatograms=$($comparison.checks.chromatogram_counts.public_headers); points=$($comparison.checks.chromatogram_counts.public_points); warnings=$(@($comparison.warnings).Count)"
        foreach ($warning in @($comparison.warnings)) { Write-Warning $warning }
    }
    if ($comparisonExitCode -ne 0) { throw "Bruker parity comparison failed ($comparisonExitCode). Report: $summaryJson" }
    Write-Host "  Comparison report: $summaryJson"
} finally {
    if ($null -ne $process) {
        try {
            if (-not $process.HasExited -and (Test-Path -LiteralPath $database)) {
                Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
                $script:requestId++
            }
        } catch {
            Write-Warning "Could not close Bruker reader project: $($_.Exception.Message)"
        }
        Stop-StreamfindMcp $process
    }
    Remove-Item -LiteralPath $database -Force -Recurse -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath "$database.data" -Force -Recurse -ErrorAction SilentlyContinue
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousServiceEndpoint
    $env:PATH = $previousPath
    Stop-Transcript | Out-Null
}
