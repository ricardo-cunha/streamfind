[CmdletBinding()]
param(
    [string]$RawPath = 'E:\example_files\raw_vendor_files\thermo\others\22090901_H2O_1_pos.raw',
    [string]$ProfileMzmlPath = 'E:\example_files\raw_vendor_files\thermo\others\profile\22090901_H2O_1_pos.mzML',
    [string]$CentroidMzmlPath = 'E:\example_files\raw_vendor_files\thermo\others\centroided\22090901_H2O_1_pos.mzML',
    [switch]$SkipBuild,
    [switch]$Packaged,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791'
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$paths = @($RawPath, $ProfileMzmlPath, $CentroidMzmlPath)
foreach ($path in $paths) {
    if (-not (Test-Path $path -PathType Leaf)) { throw "Reader fixture not found: $path" }
}
if (-not $SkipBuild) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'scripts\build\cpp\build-cpp.ps1') -Config Release -Plugins mass_spec
    if ($LASTEXITCODE -ne 0) { throw "C++ build failed ($LASTEXITCODE)" }
}

$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
if ($Packaged) {
    $executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
    $catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
    if (-not (Test-Path $executable -PathType Leaf) -or -not (Test-Path $catalogue -PathType Leaf)) {
        throw 'The packaged MCP executable or catalogue is missing; run sfdev package first.'
    }
    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
} else {
    $executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
    $env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH
}
$env:STREAMFIND_CATALOGUE = $catalogue
$runId = [Guid]::NewGuid().ToString('N')
$scratchRoot = Join-Path $repoRoot "tmp\scratch\thermo-cross-format-$runId"
New-Item -ItemType Directory -Force -Path $scratchRoot | Out-Null
$stagedNames = @('thermo_raw.raw', 'thermo_profile.mzML', 'thermo_centroid.mzML')
$stagedPaths = [System.Collections.Generic.List[string]]::new()
for ($sourceIndex = 0; $sourceIndex -lt $paths.Count; ++$sourceIndex) {
    $stagedPath = Join-Path $scratchRoot $stagedNames[$sourceIndex]
    Copy-Item -LiteralPath $paths[$sourceIndex] -Destination $stagedPath
    $stagedPaths.Add($stagedPath) | Out-Null
}
$database = Join-Path $repoRoot "tmp\projects\thermo-cross-format-$runId.sf"
$databases = @($database)
$process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
$openProjects = [System.Collections.Generic.List[string]]::new()

function Wait-ReaderWorkflow {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][string]$Database,
        [Parameter(Mandatory = $true)][int]$RequestId
    )
    $deadline = [DateTime]::UtcNow.AddMinutes(20)
    $lastState = ''
    $connectionFailures = 0
    do {
        Start-Sleep -Milliseconds 500
        try {
            $execution = Invoke-McpTool $Process $RequestId 'get_workflow_execution' @{ project_path = $Database }
            $connectionFailures = 0
        } catch {
            if ($_.Exception.Message -match 'service connection failed while receiving a response' -and
                $connectionFailures -lt 4) {
                $connectionFailures++
                Write-Warning "Transient packaged-service response failure while polling; retry $connectionFailures/4."
                Start-Sleep -Seconds 1
                continue
            }
            throw
        }
        $state = [string]$execution.state
        if ($state -ne $lastState) {
            Write-Host "  Thermo workflow state=$state ($Database)"
            $lastState = $state
        }
        if ([DateTime]::UtcNow -gt $deadline) {
            throw "Thermo cross-format workflow timed out for $Database"
        }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        throw "Thermo cross-format workflow ended in state '$state': $($execution | ConvertTo-Json -Depth 8 -Compress)"
    }
}

function Read-ReaderArtifacts {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][int]$Id,
        [Parameter(Mandatory = $true)][string]$Database,
        [Parameter(Mandatory = $true)][string[]]$SourcePaths
    )

    Invoke-McpTool $Process $Id 'create' @{ project_path = $Database; plugin = 'mass_spec' } | Out-Null
    $openProjects.Add($Database) | Out-Null
    $workflow = @{
        metadata = @{
            name = 'Test thermo cross format'
            description = 'Run the streamfind development workflow for test thermo cross format.'
            schema_version = 3
            workflow_id = 'test-thermo-cross-format'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($SourcePaths) }; inputs = @{}; position = @{} },
            # Empty indices select all headers, so scan identity and metadata
            # are checked across the complete acquisition.
            @{ id = 2; operation = 'mass_spec.base.get_spectra_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} },
            # Preserve negative baseline/profile values too. A zero threshold
            # silently drops them, so the point result no longer has the
            # header-declared array length and cannot be compared losslessly.
            @{ id = 3; operation = 'mass_spec.base.get_raw_spectra'; parameters = @{ analysis_names = @(); indices = @(0); min_intensity_ms1 = -1.7976931348623157E+308; min_intensity_ms2 = -1.7976931348623157E+308 }; inputs = @{}; position = @{} },
            @{ id = 4; operation = 'mass_spec.chromatograms.get_chromatograms_headers'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} },
            @{ id = 5; operation = 'mass_spec.base.get_raw_chromatograms'; parameters = @{ analysis_names = @(); indices = @() }; inputs = @{}; position = @{} }
        )
        connections = @(
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' },
            @{ source_operation = 1; source_port = 'spectra_headers_result'; target_operation = 2; target_port = 'spectra_headers_result' },
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 3; target_port = 'analyses_result' },
            @{ source_operation = 2; source_port = 'spectra_headers_result'; target_operation = 3; target_port = 'spectra_headers_result' },
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 4; target_port = 'analyses_result' },
            @{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = 4; target_port = 'chromatograms_headers_result' },
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 5; target_port = 'analyses_result' },
            @{ source_operation = 4; source_port = 'chromatograms_headers_result'; target_operation = 5; target_port = 'chromatograms_headers_result' }
        )
    }
    $currentWorkflow = Invoke-McpTool $Process ($Id + 1) 'get_workflow' @{ project_path = $Database }
    $workflow.metadata.definition_revision = [int]$currentWorkflow.metadata.definition_revision
    Invoke-McpTool $Process ($Id + 2) 'set_workflow' @{ project_path = $Database; workflow = $workflow } | Out-Null
    $validation = Invoke-McpTool $Process ($Id + 3) 'validate_workflow' @{ project_path = $Database; workflow = $workflow }
    if (-not $validation.valid) { throw "Cross-format workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)" }
    Invoke-McpTool $Process ($Id + 4) 'run_workflow' @{ project_path = $Database } | Out-Null
    Wait-ReaderWorkflow $Process $Database ($Id + 5)
    $inventory = @(Invoke-McpTool $Process ($Id + 6) 'get_result_inventory' @{ project_path = $Database })
    $header = @($inventory | Where-Object {
            [string]$_.contract_id -eq 'spectra_headers_result' -and
            [string]$_.producer_instance -eq '1' -and
            [string]$_.status -eq 'published'
        })
    $spectra = @($inventory | Where-Object {
            [string]$_.contract_id -eq 'spectra_result' -and
            [string]$_.producer_instance -eq '3' -and
            [string]$_.status -eq 'published'
        })
    $chromHeaders = @($inventory | Where-Object {
            [string]$_.contract_id -eq 'chromatograms_headers_result' -and
            [string]$_.producer_instance -eq '4' -and
            [string]$_.status -eq 'published'
        })
    $chromatograms = @($inventory | Where-Object {
            [string]$_.contract_id -eq 'chromatograms_result' -and
            [string]$_.producer_instance -eq '5' -and
            [string]$_.status -eq 'published'
        })
    if ($header.Count -ne 1 -or $spectra.Count -ne 1 -or $chromHeaders.Count -ne 1 -or $chromatograms.Count -ne 1) {
        throw "Cross-format artifacts were not published: $($inventory | ConvertTo-Json -Compress -Depth 5)"
    }

    $summaryResult = @($inventory | Where-Object {
            [string]$_.contract_id -eq 'analyses_result' -and
            [string]$_.producer_instance -eq '1' -and
            [string]$_.status -eq 'published'
        })
    if ($summaryResult.Count -ne 1) { throw 'The read operation did not publish one analyses summary result.' }
    $analysisRows = [System.Collections.Generic.List[object]]::new()
    $summaryOffset = 0
    $requestId = $Id + 7
    do {
        $summaryPage = @(Invoke-McpTool $Process $requestId 'request_result' @{
                project_path = $Database
                result_id = [string]$summaryResult[0].result_id
                include_data = $true
                columns = @('analysis', 'file_path', 'format', 'number_spectra', 'number_chromatograms')
                limit = 100
                offset = $summaryOffset
            })
        $requestId++
        if ($summaryPage.Count -ne 1) { throw "Could not read analysis summary at offset $summaryOffset." }
        foreach ($row in @($summaryPage[0].data)) { $analysisRows.Add($row) }
        $summaryOffset += [int]$summaryPage[0].returned_rows
    } while ($summaryPage[0].has_more)
    if ($analysisRows.Count -ne $SourcePaths.Count) {
        throw "Expected $($SourcePaths.Count) analysis summaries, received $($analysisRows.Count)."
    }

    $headerRows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $Process $requestId 'request_result' @{
                project_path = $Database
                result_id = [string]$header[0].result_id
                include_data = $true
                columns = @(
                    'analysis', 'index', 'scan', 'array_length', 'level', 'mode', 'polarity',
                    'lowmz', 'highmz', 'bpmz', 'bpint', 'tic', 'rt', 'mobility',
                    'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz',
                    'precursor_intensity', 'precursor_charge', 'activation_ce', 'configuration'
                )
                limit = 10000
                offset = $offset
            })
        $requestId++
        if ($page.Count -ne 1) { throw "Could not read Thermo header result at offset $offset" }
        $returnedRows = [int]$page[0].returned_rows
        if ($returnedRows -gt 0 -and $null -eq $page[0].data) {
            throw "Thermo header result had no data at offset $offset"
        }
        foreach ($row in @($page[0].data)) { $headerRows.Add($row) }
        if ($returnedRows -eq 0 -and $page[0].has_more) {
            throw 'Thermo header result returned an empty page before completion.'
        }
        $offset += $returnedRows
    } while ($page[0].has_more)

    $spectrumPoints = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $spectraData = @(Invoke-McpTool $Process $requestId 'request_result' @{
                project_path = $Database
                result_id = [string]$spectra[0].result_id
                include_data = $true
                columns = @('analysis', 'mz', 'intensity')
                limit = 10000
                offset = $offset
            })
        $requestId++
        if ($spectraData.Count -ne 1) { throw "Could not read Thermo spectrum points at offset $offset" }
        if ($spectraData[0].returned_rows -gt 0 -and $null -eq $spectraData[0].data) {
            throw "Thermo spectrum points had no data at offset $offset"
        }
        foreach ($row in @($spectraData[0].data)) { $spectrumPoints.Add($row) }
        if ($spectraData[0].returned_rows -eq 0 -and $spectraData[0].has_more) {
            throw 'Thermo spectrum points returned an empty page before completion.'
        }
        $offset += [int]$spectraData[0].returned_rows
    } while ($spectraData[0].has_more)
    if ($headerRows.Count -eq 0) {
        throw 'Cross-format header result data was empty.'
    }
    if ($spectrumPoints.Count -eq 0) {
        throw "Flattened spectrum result data was empty (row_count=$($spectraData[0].row_count), returned_rows=$($spectraData[0].returned_rows), has_more=$($spectraData[0].has_more), first_header=$($headerRows[0] | ConvertTo-Json -Compress -Depth 5), result=$($spectraData[0] | ConvertTo-Json -Compress -Depth 5))."
    }
    $chromatogramHeaderRows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $Process $requestId 'request_result' @{
                project_path = $Database
                result_id = [string]$chromHeaders[0].result_id
                include_data = $true
                columns = @('analysis', 'index', 'chromatogram_id', 'array_length', 'chromatogram_type', 'units', 'start_time', 'end_time')
                limit = 10000
                offset = $offset
            })
        $requestId++
        if ($page.Count -ne 1) { throw "Could not read Thermo chromatogram headers at offset $offset" }
        if ([int]$page[0].returned_rows -gt 0 -and $null -eq $page[0].data) {
            throw "Thermo chromatogram headers had no data at offset $offset"
        }
        foreach ($row in @($page[0].data)) { $chromatogramHeaderRows.Add($row) }
        if ([int]$page[0].returned_rows -eq 0 -and $page[0].has_more) {
            throw 'Thermo chromatogram headers returned an empty page before completion.'
        }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)

    $chromatogramPointRows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $Process $requestId 'request_result' @{
                project_path = $Database
                result_id = [string]$chromatograms[0].result_id
                include_data = $true
                columns = @('analysis', 'index', 'rt', 'raw_intensity')
                limit = 10000
                offset = $offset
            })
        $requestId++
        if ($page.Count -ne 1) { throw "Could not read Thermo chromatogram points at offset $offset" }
        if ([int]$page[0].returned_rows -gt 0 -and $null -eq $page[0].data) {
            throw "Thermo chromatogram points had no data at offset $offset"
        }
        foreach ($row in @($page[0].data)) { $chromatogramPointRows.Add($row) }
        if ([int]$page[0].returned_rows -eq 0 -and $page[0].has_more) {
            throw 'Thermo chromatogram points returned an empty page before completion.'
        }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)
    $expectedChromatogramHeaders = [int64](($analysisRows | Measure-Object -Property number_chromatograms -Sum).Sum)
    $expectedChromatogramPoints = [int64](($chromatogramHeaderRows | Measure-Object -Property array_length -Sum).Sum)
    if ($chromatogramHeaderRows.Count -ne $expectedChromatogramHeaders -or
        $chromatogramPointRows.Count -ne $expectedChromatogramPoints) {
        throw "Chromatogram outputs do not match the published summaries/headers: expected $expectedChromatogramHeaders headers and $expectedChromatogramPoints points; received $($chromatogramHeaderRows.Count) and $($chromatogramPointRows.Count)."
    }
    Invoke-McpTool $Process ($requestId + 1) 'close' @{ project_path = $Database } | Out-Null
    $openProjects.Remove($Database) | Out-Null
    return [pscustomobject]@{
        Analyses = $analysisRows.ToArray()
        Headers = $headerRows.ToArray()
        Spectra = $spectrumPoints.ToArray()
        ChromatogramHeaders = $chromatogramHeaderRows.ToArray()
        ChromatogramPoints = $chromatogramPointRows.ToArray()
    }
}

function Compare-HeaderTables {
    param(
        [Parameter(Mandatory = $true)][object[]]$Left,
        [Parameter(Mandatory = $true)][object[]]$Right,
        [Parameter(Mandatory = $true)][string]$Label,
        [Parameter(Mandatory = $true)][bool]$CompareArrayLength,
        [bool]$CompareMode = $true
    )
    if ($Left.Count -ne $Right.Count) {
        throw "$Label header row counts differ: $($Left.Count) vs $($Right.Count)"
    }
    # Both Thermo RAW and the matched mzML native IDs expose the vendor scan
    # number; compare it along with normalized row index and scan metadata.
    $integerColumns = @('index', 'scan', 'level', 'polarity', 'configuration', 'precursor_charge')
    if ($CompareMode) { $integerColumns += 'mode' }
    $realColumns = @('lowmz', 'highmz', 'bpmz', 'bpint', 'tic', 'rt', 'mobility', 'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz', 'precursor_intensity', 'activation_ce')
    if ($CompareArrayLength) { $integerColumns += 'array_length' }
    $maxError = @{}
    foreach ($column in $realColumns) { $maxError[$column] = 0.0 }
    $strictRealColumns = @('rt', 'mobility', 'window_mz', 'window_mzlow', 'window_mzhigh', 'tic', 'bpint',
                           'precursor_mz', 'activation_ce')
    for ($rowIndex = 0; $rowIndex -lt $Left.Count; ++$rowIndex) {
        $leftRow = $Left[$rowIndex]
        $rightRow = $Right[$rowIndex]
        foreach ($column in ($integerColumns + $realColumns)) {
            if (-not ($leftRow.PSObject.Properties.Name -contains $column) -or
                -not ($rightRow.PSObject.Properties.Name -contains $column)) {
                throw "$Label is missing header column '$column' at row $rowIndex"
            }
        }
        foreach ($column in $integerColumns) {
            if ([int64]$leftRow.$column -ne [int64]$rightRow.$column) {
                throw "$Label mismatch at row $rowIndex column ${column}: $($leftRow.$column) vs $($rightRow.$column)"
            }
        }
        foreach ($column in $realColumns) {
            $leftValue = $leftRow.$column
            $rightValue = $rightRow.$column
            if ($null -eq $leftValue -or $null -eq $rightValue) {
                if ($column -in @('tic', 'bpint')) {
                    throw "$Label is missing the required $column scan summary at row $rowIndex."
                }
                if ($column -in $strictRealColumns -and $null -ne $leftValue -and $null -ne $rightValue) {
                    throw "$Label mismatch at row $rowIndex column ${column}: $leftValue vs $rightValue"
                }
                continue
            }
            $numericDifference = [math]::Abs([double]$leftValue - [double]$rightValue)
            if ($numericDifference -gt $maxError[$column]) { $maxError[$column] = $numericDifference }
            $tolerance = if ($column -eq 'rt') { 0.01 } elseif ($column -match 'mz|bpmz|precursor') { 0.01 } else { 0.1 }
            if ($column -in $strictRealColumns -and $numericDifference -gt $tolerance) {
                throw "$Label mismatch at row $rowIndex column ${column}: $leftValue vs $rightValue (rt $($leftRow.rt)/$($rightRow.rt), levels $($leftRow.level)/$($rightRow.level), precursor $($leftRow.precursor_mz)/$($rightRow.precursor_mz), windows $($leftRow.window_mzlow)-$($leftRow.window_mzhigh) / $($rightRow.window_mzlow)-$($rightRow.window_mzhigh))"
            }
        }
    }
    $ms2Count = @($Left | Where-Object { [int]$_.level -ge 2 }).Count
    Write-Host "$Label passed: $($Left.Count) scans, $ms2Count MS2 scans."
    Write-Host "$Label maximum numeric differences: $($maxError | ConvertTo-Json -Compress)"
    Write-Host "$Label source-dependent summary fields were validated for presence and numeric form; TIC/BPC intensities were compared exactly. Other source-dependent values recorded without strict parity: lowmz, highmz, bpmz, precursor_intensity"
}

function Assert-ThermoChromatogramCoherence {
    param(
        [Parameter(Mandatory = $true)][pscustomobject]$ReaderData,
        [Parameter(Mandatory = $true)][string]$Label
    )
    $maximumTimeDelta = 0.0
    $maximumIntensityDelta = 0.0
    foreach ($chromHeader in $ReaderData.ChromatogramHeaders) {
        $trace = @($ReaderData.ChromatogramPoints | Where-Object { [int]$_.index -eq [int]$chromHeader.index })
        if ($trace.Count -ne [int]$chromHeader.array_length) {
            throw "$Label chromatogram '$($chromHeader.chromatogram_id)' declares $($chromHeader.array_length) points but returned $($trace.Count)."
        }
        $type = [string]$chromHeader.chromatogram_type
        if ($type -notin @('TIC', 'BPC')) {
            $type = if ([string]$chromHeader.chromatogram_id -match '(?i)BPC|base.?peak') { 'BPC' }
                    elseif ([string]$chromHeader.chromatogram_id -match '(?i)TIC|total.?ion') { 'TIC' }
                    else { '' }
        }
        if (-not $type) { continue }
        if ($trace.Count -ne $ReaderData.Headers.Count) {
            throw "$Label $type chromatogram has $($trace.Count) points for $($ReaderData.Headers.Count) spectrum headers."
        }
        $value_column = if ($type -eq 'TIC') { 'tic' } else { 'bpint' }
        for ($pointIndex = 0; $pointIndex -lt $trace.Count; ++$pointIndex) {
            $point = $trace[$pointIndex]
            $scanHeader = $ReaderData.Headers[$pointIndex]
            $timeDelta = [math]::Abs([double]$point.rt - [double]$scanHeader.rt)
            $intensityDelta = [math]::Abs([double]$point.raw_intensity - [double]$scanHeader.$value_column)
            if ($timeDelta -gt $maximumTimeDelta) { $maximumTimeDelta = $timeDelta }
            if ($intensityDelta -gt $maximumIntensityDelta) { $maximumIntensityDelta = $intensityDelta }
            $intensityTolerance = [math]::Max(0.001, [math]::Abs([double]$scanHeader.$value_column) * 1.0e-6)
            if ($timeDelta -gt 0.001 -or $intensityDelta -gt $intensityTolerance) {
                throw "$Label $type point $pointIndex differs from its spectrum header: RT delta $timeDelta s, intensity delta $intensityDelta."
            }
        }
    }
    $traceIds = @($ReaderData.ChromatogramHeaders | ForEach-Object { [string]$_.chromatogram_id }) -join ', '
    Write-Host "$Label chromatograms matched their spectrum header TIC/BPC values: $($ReaderData.ChromatogramHeaders.Count) headers [$traceIds], $($ReaderData.ChromatogramPoints.Count) points, max time delta=$maximumTimeDelta s, max intensity delta=$maximumIntensityDelta."
}

try {
    Initialize-Mcp $process | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $repoRoot 'tmp\projects') | Out-Null
    $combined = Read-ReaderArtifacts $process 10 $database $stagedPaths.ToArray()
    $results = foreach ($sourceIndex in 0..($paths.Count - 1)) {
        $stagedPath = [System.IO.Path]::GetFullPath($stagedPaths[$sourceIndex])
        $analysis = @($combined.Analyses | Where-Object {
                [System.IO.Path]::GetFullPath([string]$_.file_path) -eq $stagedPath
            })
        if ($analysis.Count -ne 1) {
            throw "Could not uniquely map staged input $stagedPath to a public analysis summary; matches=$($analysis.Count)."
        }
        $analysisName = [string]$analysis[0].analysis
        $headers = @($combined.Headers | Where-Object { [string]$_.analysis -eq $analysisName } | Sort-Object { [int]$_.index })
        $spectrumPoints = @($combined.Spectra | Where-Object { [string]$_.analysis -eq $analysisName })
        $chromHeaders = @($combined.ChromatogramHeaders | Where-Object { [string]$_.analysis -eq $analysisName } | Sort-Object { [int]$_.index })
        $chromPoints = @($combined.ChromatogramPoints | Where-Object { [string]$_.analysis -eq $analysisName })
        if ($headers.Count -eq 0 -or $spectrumPoints.Count -eq 0) {
            throw "The public workflow returned incomplete spectrum artifacts for $($paths[$sourceIndex]) (analysis=$analysisName)."
        }
        if ($chromHeaders.Count -ne [int]$analysis[0].number_chromatograms) {
            throw "Summary reports $($analysis[0].number_chromatograms) chromatograms but public header rows returned $($chromHeaders.Count) for $analysisName."
        }
        $expectedChromPoints = [int64](($chromHeaders | Measure-Object -Property array_length -Sum).Sum)
        if ($chromPoints.Count -ne $expectedChromPoints) {
            throw "Chromatogram headers declare $expectedChromPoints points but public outputs contain $($chromPoints.Count) for $analysisName."
        }
        [pscustomobject]@{
            Path = $paths[$sourceIndex]
            Analysis = $analysisName
            Summary = $analysis[0]
            Headers = $headers
            Spectra = $spectrumPoints
            ChromatogramHeaders = $chromHeaders
            ChromatogramPoints = $chromPoints
        }
    }
    $raw = $results[0]
    $profile = $results[1]
    $centroid = $results[2]
    Assert-ThermoChromatogramCoherence $raw 'RAW'
    Assert-ThermoChromatogramCoherence $profile 'Profile mzML'
    Assert-ThermoChromatogramCoherence $centroid 'Centroid mzML'
    $rawHeader = $raw.Headers[0]
    $profileHeader = $profile.Headers[0]
    $centroidHeader = $centroid.Headers[0]
    if ([int]$rawHeader.level -ne [int]$centroidHeader.level -or [int]$rawHeader.polarity -ne [int]$centroidHeader.polarity) {
        throw 'RAW and centroid mzML metadata disagree for the first scan.'
    }
    if ([math]::Abs([double]$rawHeader.rt - [double]$centroidHeader.rt) -gt 0.01) {
        throw 'RAW and centroid mzML retention times disagree for the first scan.'
    }
    Compare-HeaderTables $raw.Headers $centroid.Headers 'RAW vs centroid mzML' $true
    Compare-HeaderTables $raw.Headers $profile.Headers 'RAW vs profile mzML' $false $false
    Compare-HeaderTables $profile.Headers $centroid.Headers 'profile vs centroid mzML scan metadata' $false $false
    $profileModeCounts = @($profile.Headers | Group-Object { "$($_.level)/$($_.mode)" } | ForEach-Object { "$($_.Name)=$($_.Count)" })
    $centroidModeCounts = @($centroid.Headers | Group-Object { "$($_.level)/$($_.mode)" } | ForEach-Object { "$($_.Name)=$($_.Count)" })
    $profileModeZeroCount = @($profile.Headers | Where-Object { [int]$_.mode -eq 0 }).Count
    $centroidModeOneCount = @($centroid.Headers | Where-Object { [int]$_.mode -eq 1 }).Count
    $invalidProfileMode = @($profile.Headers | Where-Object { [int]$_.mode -ne 0 }).Count
    $invalidCentroidMode = @($centroid.Headers | Where-Object { [int]$_.mode -ne 1 }).Count
    if ($profileModeZeroCount -eq 0 -or $centroidModeOneCount -eq 0 -or $invalidProfileMode -gt 0 -or $invalidCentroidMode -gt 0) {
        throw "The paired mzML files do not contain expected profile and centroid scans (profile-mode scans=$profileModeZeroCount; centroid-mode scans=$centroidModeOneCount)."
    }
    $profileLongerCount = 0
    $profileEqualCount = 0
    $profileShorterCount = 0
    for ($scanIndex = 0; $scanIndex -lt $profile.Headers.Count; ++$scanIndex) {
        $profileLength = [int]$profile.Headers[$scanIndex].array_length
        $centroidLength = [int]$centroid.Headers[$scanIndex].array_length
        if ($profileLength -gt $centroidLength) { $profileLongerCount++ }
        elseif ($profileLength -lt $centroidLength) { $profileShorterCount++ }
        else { $profileEqualCount++ }
    }
    if ($profileLongerCount -ne $profile.Headers.Count -or $profileEqualCount -ne 0 -or $profileShorterCount -ne 0) {
        throw "The selected profile/centroid pair did not retain the expected profile arrays at every scan (profile longer=$profileLongerCount, equal=$profileEqualCount, shorter=$profileShorterCount, total=$($profile.Headers.Count))."
    }
    Write-Host "Thermo cross-format metadata check passed."
    Write-Host "RAW first scan:       level=$($rawHeader.level) polarity=$($rawHeader.polarity) rt=$($rawHeader.rt) points=$($rawHeader.array_length)"
    Write-Host "Profile mzML first:   level=$($profileHeader.level) polarity=$($profileHeader.polarity) rt=$($profileHeader.rt) points=$($profileHeader.array_length)"
    Write-Host "Centroid mzML first:  level=$($centroidHeader.level) polarity=$($centroidHeader.polarity) rt=$($centroidHeader.rt) points=$($centroidHeader.array_length)"
    Write-Host "Profile mzML mode counts by MS level/mode: $($profileModeCounts -join ', ')"
    Write-Host "Centroid mzML mode counts by MS level/mode: $($centroidModeCounts -join ', ')"
    Write-Host "Profile/centroid representation verified from mzML CV declarations; per-scan array lengths: profile longer=$profileLongerCount, equal=$profileEqualCount, shorter=$profileShorterCount."
    if ($profile.Spectra.Count -ne [int]$profileHeader.array_length -or
        $centroid.Spectra.Count -ne [int]$centroidHeader.array_length) {
        throw "Profile/centroid first-spectrum point counts disagree with headers: $($profile.Spectra.Count)/$($profileHeader.array_length), $($centroid.Spectra.Count)/$($centroidHeader.array_length)."
    }
    Write-Host "Profile first-spectrum array returned $($profile.Spectra.Count) points; centroid first-spectrum array returned $($centroid.Spectra.Count) points."
    if ($raw.Spectra.Count -ne [int]$rawHeader.array_length -or
        $centroid.Spectra.Count -ne [int]$centroidHeader.array_length) {
        throw "RAW/centroid first-spectrum point counts disagree with headers: $($raw.Spectra.Count)/$($rawHeader.array_length), $($centroid.Spectra.Count)/$($centroidHeader.array_length)."
    }
    if ($raw.Spectra.Count -ne $centroid.Spectra.Count) {
        throw "RAW and centroid mzML first spectrum point counts differ: $($raw.Spectra.Count) vs $($centroid.Spectra.Count)."
    }
    $maximumMzError = 0.0
    $maximumIntensityError = 0.0
    for ($pointIndex = 0; $pointIndex -lt $raw.Spectra.Count; ++$pointIndex) {
        $rawPoint = $raw.Spectra[$pointIndex]
        $centroidPoint = $centroid.Spectra[$pointIndex]
        foreach ($column in @('mz', 'intensity')) {
            if (-not ($rawPoint.PSObject.Properties.Name -contains $column) -or
                -not ($centroidPoint.PSObject.Properties.Name -contains $column)) {
                throw "Spectrum parity data does not contain the expected '$column' column."
            }
            $numericDifference = [math]::Abs([double]$rawPoint.$column - [double]$centroidPoint.$column)
            if ($column -eq 'mz') {
                if ($numericDifference -gt $maximumMzError) { $maximumMzError = $numericDifference }
                if ($numericDifference -gt 0.0001) { throw "RAW and centroid mzML m/z differ at first-spectrum point $pointIndex by $numericDifference Da." }
            } else {
                if ($numericDifference -gt $maximumIntensityError) { $maximumIntensityError = $numericDifference }
                if ($numericDifference -gt 0.0001) { throw "RAW and centroid mzML intensity differs at first-spectrum point $pointIndex by $numericDifference." }
            }
        }
    }
    Write-Host "RAW and centroid mzML full first spectrum matched: $($raw.Spectra.Count) points, max m/z error=$maximumMzError Da, max intensity error=$maximumIntensityError."

    $reopenRequestId = 1000
    $reopenedInventory = @(Invoke-McpTool $process $reopenRequestId 'get_result_inventory' @{ project_path = $database })
    $openProjects.Add($database) | Out-Null
    $reopenRequestId++
    $persistedResults = @(
        @{ Producer = '1'; Port = 'analyses_result'; ExpectedRows = $combined.Analyses.Count; Columns = @('analysis', 'file_path', 'number_spectra') },
        @{ Producer = '1'; Port = 'spectra_headers_result'; ExpectedRows = $combined.Headers.Count; Columns = @('analysis', 'index', 'scan', 'level', 'rt', 'array_length') },
        @{ Producer = '3'; Port = 'spectra_result'; ExpectedRows = $combined.Spectra.Count; Columns = @('analysis', 'mz', 'intensity') },
        @{ Producer = '4'; Port = 'chromatograms_headers_result'; ExpectedRows = $combined.ChromatogramHeaders.Count; Columns = @('analysis', 'index', 'chromatogram_id', 'array_length') },
        @{ Producer = '5'; Port = 'chromatograms_result'; ExpectedRows = $combined.ChromatogramPoints.Count; Columns = @('analysis', 'index', 'rt', 'raw_intensity') }
    )
    foreach ($persisted in $persistedResults) {
        $published = @($reopenedInventory | Where-Object {
                [string]$_.producer_instance -eq $persisted.Producer -and
                [string]$_.contract_id -eq $persisted.Port -and
                [string]$_.status -eq 'published'
            })
        if ($published.Count -ne 1) {
            throw "Project reopen did not preserve producer $($persisted.Producer) output '$($persisted.Port)'."
        }
        $persistedPage = @(Invoke-McpTool $process $reopenRequestId 'request_result' @{
                project_path = $database
                result_id = [string]$published[0].result_id
                include_data = $true
                columns = $persisted.Columns
                limit = 1
                offset = 0
            })
        $reopenRequestId++
        if ($persistedPage.Count -ne 1 -or
            [int64]$persistedPage[0].row_count -ne [int64]$persisted.ExpectedRows -or
            [int]$persistedPage[0].returned_rows -ne 1 -or
            @($persistedPage[0].data).Count -ne 1) {
            throw "Project reopen returned incomplete '$($persisted.Port)' data: $($persistedPage | ConvertTo-Json -Depth 6 -Compress)"
        }
        Write-Host "Project reopen preserved $($persisted.Port): $($persistedPage[0].row_count) rows queryable."
    }
    Invoke-McpTool $process $reopenRequestId 'close' @{ project_path = $database } | Out-Null
    $openProjects.Remove($database) | Out-Null
    Write-Host 'Thermo project closed, reopened, and closed after persisted-result checks.'
}
finally {
    try {
        $closeRequestId = 900
        foreach ($database in @($openProjects.ToArray())) {
            try {
                Invoke-McpTool $process $closeRequestId 'close' @{ project_path = $database } | Out-Null
            } catch {
                Write-Warning "Could not close Thermo check project $database before shutdown: $($_.Exception.Message)"
            }
            $closeRequestId++
        }
        Stop-StreamfindMcp $process
    } finally {
        $projectRoot = (Resolve-Path (Join-Path $repoRoot 'tmp\projects')).Path.TrimEnd('\')
        foreach ($database in $databases) {
            foreach ($target in @($database, [System.IO.Path]::ChangeExtension($database, '.data'))) {
                $fullTarget = [System.IO.Path]::GetFullPath($target)
                if (-not $fullTarget.StartsWith($projectRoot + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
                    throw "Refusing to remove a Thermo check artifact outside tmp\projects: $fullTarget"
                }
                Remove-Item -LiteralPath $fullTarget -Force -Recurse -ErrorAction SilentlyContinue
            }
        }
        $scratchParent = (Resolve-Path (Join-Path $repoRoot 'tmp\scratch')).Path.TrimEnd('\')
        $fullScratchRoot = [System.IO.Path]::GetFullPath($scratchRoot)
        if (-not $fullScratchRoot.StartsWith($scratchParent + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove Thermo staging data outside tmp\scratch: $fullScratchRoot"
        }
        Remove-Item -LiteralPath $fullScratchRoot -Force -Recurse -ErrorAction SilentlyContinue
        $env:STREAMFIND_CATALOGUE = $previousCatalogue
        $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    }
}
