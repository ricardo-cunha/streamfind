[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$RawWiffPath,
    [Parameter(Mandatory = $true)][string]$MzmlReferencePaths,
    [string]$ExpectedWindows = '',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$RawWiffPath = (Resolve-Path -LiteralPath $RawWiffPath -ErrorAction Stop).Path
$referencePaths = @($MzmlReferencePaths -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | ForEach-Object {
        (Resolve-Path -LiteralPath $_ -ErrorAction Stop).Path
    })
if ([System.IO.Path]::GetExtension($RawWiffPath) -ine '.wiff') {
    throw "Expected a SCIEX WIFF source file: $RawWiffPath"
}
if ($referencePaths.Count -eq 0) {
    throw 'At least one matched mzML reference is required.'
}
$serviceUri = $null
if ([string]::IsNullOrWhiteSpace($env:STREAMFIND_SERVICE_ENDPOINT) -or
    -not [Uri]::TryCreate($env:STREAMFIND_SERVICE_ENDPOINT, [UriKind]::Absolute, [ref]$serviceUri) -or
    $serviceUri.Scheme -notin @('http', 'https') -or
    $serviceUri.Host -notin @('127.0.0.1', 'localhost') -or
    $serviceUri.Port -lt 8791 -or $serviceUri.Port -gt 8890) {
    throw 'Set STREAMFIND_SERVICE_ENDPOINT to the running local service for this worktree on a port from 8791 through 8890.'
}
$env:STREAMFIND_SERVICE_ENDPOINT = $serviceUri.AbsoluteUri.TrimEnd('/')

if (-not $SkipBuild) {
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mass_spec_plugin
    if ($LASTEXITCODE -ne 0) { throw "Mass-spec plugin build failed ($LASTEXITCODE)" }
    & pwsh -NoProfile -File (Join-Path $repoRoot 'scripts\sfdev.ps1') build backend --target streamfind_mcp
    if ($LASTEXITCODE -ne 0) { throw "MCP build failed ($LASTEXITCODE)" }
}

$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
$runId = [Guid]::NewGuid().ToString('N')
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$reportRoot = Join-Path $repoRoot 'tmp\reader-parity\sciex-isolation'
$logRoot = Join-Path $repoRoot 'tmp\logs'
New-Item -ItemType Directory -Force -Path $projectRoot, $reportRoot, $logRoot | Out-Null
$transcriptPath = Join-Path $logRoot "sciex-isolation-$runId.log"
Start-Transcript -LiteralPath $transcriptPath | Out-Null

$env:STREAMFIND_CATALOGUE = $catalogue
$env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH
$process = $null
$script:requestId = 2
$openProject = $null

function Get-ReaderHeaders {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][string]$Path
    )

    $script:openProject = Join-Path $projectRoot "sciex-isolation-$runId-$($script:requestId).sf"
    Invoke-McpTool $Process $script:requestId 'create' @{
        project_path = $script:openProject
        plugin = 'mass_spec'
    } | Out-Null
    $script:requestId++

    $workflow = @{
        metadata = @{
            name = 'Verify sciex tof isolation'
            description = 'Run the streamfind development workflow for verify sciex tof isolation.'
            schema_version = 3
            workflow_id = 'verify-sciex-tof-isolation'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{
                id = 1
                operation = 'mass_spec.base.read_mass_spec_files'
                parameters = @{ source_paths = @($Path) }
                inputs = @{}
                position = @{}
            }
        )
        connections = @()
    }
    $workflowInfo = Invoke-McpTool $Process $script:requestId 'get_workflow' @{
        project_path = $script:openProject
    }
    $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $Process $script:requestId 'set_workflow' @{
        project_path = $script:openProject
        workflow = $workflow
    } | Out-Null
    $script:requestId++
    $validation = Invoke-McpTool $Process $script:requestId 'validate_workflow' @{
        project_path = $script:openProject
        workflow = $workflow
    }
    $script:requestId++
    if (-not $validation.valid) {
        throw "Public reader workflow was invalid for ${Path}: $($validation | ConvertTo-Json -Compress -Depth 6)"
    }
    Invoke-McpTool $Process $script:requestId 'run_workflow' @{ project_path = $script:openProject } | Out-Null
    $script:requestId++

    $deadline = [DateTime]::UtcNow.AddHours(1)
    $state = ''
    do {
        Start-Sleep -Milliseconds 500
        $execution = Invoke-McpTool $Process $script:requestId 'get_workflow_execution' @{
            project_path = $script:openProject
        }
        $script:requestId++
        $state = [string]$execution.state
        if ([DateTime]::UtcNow -gt $deadline) {
            throw "Public reader timed out while parsing $Path."
        }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        throw "Public reader did not complete for $Path (state=$state): $($execution | ConvertTo-Json -Compress -Depth 6)"
    }

    $inventory = @(Invoke-McpTool $Process $script:requestId 'get_result_inventory' @{
            project_path = $script:openProject
        })
    $script:requestId++
    $published = @($inventory | Where-Object {
            [string]$_.producer_instance -eq '1' -and
            [string]$_.contract_id -eq 'spectra_headers_result' -and
            [string]$_.status -eq 'published'
        })
    if ($published.Count -ne 1) {
        throw "Public reader did not publish one spectrum-header table for $Path."
    }

    $resultId = [string]$published[0].result_id
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $Process $script:requestId 'request_result' @{
                project_path = $script:openProject
                result_id = $resultId
                include_data = $true
                columns = @('index', 'scan', 'level', 'polarity', 'rt', 'window_mz', 'window_mzlow', 'window_mzhigh', 'precursor_mz')
                limit = 10000
                offset = $offset
            })
        $script:requestId++
        if ($page.Count -ne 1 -or $null -eq $page[0].data) {
            throw "Public reader header rows were unavailable for $Path at offset $offset."
        }
        foreach ($row in @($page[0].data)) { $rows.Add($row) }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)

    if ($rows.Count -eq 0) { throw "Public reader returned no spectrum headers for $Path." }
    return ,@($rows)
}

function Close-ReaderProject {
    if ($null -ne $openProject) {
        try {
            Invoke-McpTool $process $script:requestId 'close' @{ project_path = $openProject } | Out-Null
            $script:requestId++
        } finally {
            Remove-Item -LiteralPath $openProject -Force -Recurse -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath "$openProject.data" -Force -Recurse -ErrorAction SilentlyContinue
            $script:openProject = $null
        }
    }
}

function Get-Ms2Rows {
    param([Parameter(Mandatory = $true)][object[]]$Rows)
    return ,@($Rows | Where-Object { [int]$_.level -ge 2 })
}

function Get-WindowKeys {
    param([Parameter(Mandatory = $true)][object[]]$Rows)
    $keys = @(
        $Rows | ForEach-Object {
            if ($null -eq $_.window_mz -or $null -eq $_.window_mzlow -or $null -eq $_.window_mzhigh) {
                throw "MS2 spectrum $($_.index) has incomplete isolation-window metadata."
            }
            '{0:F4}:{1:F4}:{2:F4}' -f [double]$_.window_mz, [double]$_.window_mzlow, [double]$_.window_mzhigh
        } | Sort-Object -Unique
    )
    return $keys
}

try {
    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null

    $rawHeaders = Get-ReaderHeaders $process $RawWiffPath
    Close-ReaderProject
    $rawMs2 = Get-Ms2Rows $rawHeaders
    if ($rawMs2.Count -eq 0) { throw "No MS2 headers were returned for $RawWiffPath." }
    $rawWindowKeys = @(Get-WindowKeys $rawMs2)
    Write-Host "Raw public headers: total=$($rawHeaders.Count), MS2=$($rawMs2.Count)"
    $rawMs2 | Select-Object -First 15 index, scan, window_mz, window_mzlow, window_mzhigh | Format-Table -AutoSize | Out-String | Write-Host

    $parsedExpected = @($ExpectedWindows -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | ForEach-Object {
            $parts = $_ -split ':', 2
            if ($parts.Count -ne 2) { throw "Expected window must be expressed as low:high: $_" }
            [pscustomobject]@{ low = [double]$parts[0]; high = [double]$parts[1] }
        })
    if ($parsedExpected.Count -gt 0) {
        if ($rawWindowKeys.Count -ne $parsedExpected.Count) {
            throw "Raw WIFF has $($rawWindowKeys.Count) distinct MS2 windows; expected $($parsedExpected.Count). Found: $($rawWindowKeys -join ', ')."
        }
        foreach ($expected in $parsedExpected) {
            $match = @($rawMs2 | Where-Object {
                    [math]::Abs([double]$_.window_mzlow - $expected.low) -le 0.001 -and
                    [math]::Abs([double]$_.window_mzhigh - $expected.high) -le 0.001
                } | Select-Object -First 1)
            if ($match.Count -ne 1) {
                throw "Raw WIFF is missing expected SWATH range $($expected.low)-$($expected.high)."
            }
        }
    }

    $comparisonReports = [System.Collections.Generic.List[object]]::new()
    foreach ($referencePath in $referencePaths) {
        $referenceHeaders = Get-ReaderHeaders $process $referencePath
        Close-ReaderProject
        $referenceMs2 = Get-Ms2Rows $referenceHeaders
        $minimumReferenceCount = [math]::Ceiling($rawMs2.Count * 0.999)
        if ($referenceMs2.Count -lt $minimumReferenceCount -or $referenceMs2.Count -gt $rawMs2.Count) {
            throw "MS2 header count differs beyond the 0.1% conversion allowance for ${referencePath}: WIFF=$($rawMs2.Count), mzML=$($referenceMs2.Count)."
        }

        $maxTargetDifference = 0.0
        $maxLowerDifference = 0.0
        $maxUpperDifference = 0.0
        $maxRetentionTimeDifference = 0.0
        $asymmetricCount = 0
        $matchedCount = 0
        $rawCursor = 0
        $unmatchedRawScans = [System.Collections.Generic.List[object]]::new()
        foreach ($reference in $referenceMs2) {
            if ($null -eq $reference.rt) {
                throw "mzML header $($reference.index) has no retention time: $referencePath"
            }
            $bestIndex = -1
            $bestRtDifference = [double]::PositiveInfinity
            $searchEnd = [math]::Min($rawCursor + 32, $rawMs2.Count - 1)
            for ($candidateIndex = $rawCursor; $candidateIndex -le $searchEnd; $candidateIndex++) {
                $candidate = $rawMs2[$candidateIndex]
                if ($null -eq $candidate.rt -or
                    [math]::Abs([double]$candidate.window_mzlow - [double]$reference.window_mzlow) -gt 0.001 -or
                    [math]::Abs([double]$candidate.window_mzhigh - [double]$reference.window_mzhigh) -gt 0.001) {
                    continue
                }
                $rtDifference = [math]::Abs([double]$candidate.rt - [double]$reference.rt)
                if ($rtDifference -le 0.05 -and $rtDifference -lt $bestRtDifference) {
                    $bestIndex = $candidateIndex
                    $bestRtDifference = $rtDifference
                }
            }
            if ($bestIndex -lt 0) {
                throw "No source WIFF MS2 header matches mzML header $($reference.index) by scan order, window, and retention time: $referencePath"
            }
            $native = $rawMs2[$bestIndex]
            for ($skippedIndex = $rawCursor; $skippedIndex -lt $bestIndex; $skippedIndex++) {
                $skipped = $rawMs2[$skippedIndex]
                $unmatchedRawScans.Add([pscustomobject]@{
                        index = $skipped.index
                        scan = $skipped.scan
                        retention_time_seconds = $skipped.rt
                    })
            }
            $rawCursor = $bestIndex + 1
            $matchedCount++
            $maxRetentionTimeDifference = [math]::Max($maxRetentionTimeDifference, $bestRtDifference)
            foreach ($field in @('window_mz', 'window_mzlow', 'window_mzhigh')) {
                if ($null -eq $native.$field -or $null -eq $reference.$field) {
                    throw "Missing $field on matched MS2 row $($reference.index) in $referencePath."
                }
                $difference = [math]::Abs([double]$native.$field - [double]$reference.$field)
                switch ($field) {
                    'window_mz' { $maxTargetDifference = [math]::Max($maxTargetDifference, $difference) }
                    'window_mzlow' { $maxLowerDifference = [math]::Max($maxLowerDifference, $difference) }
                    'window_mzhigh' { $maxUpperDifference = [math]::Max($maxUpperDifference, $difference) }
                }
                if ($difference -gt 0.001) {
                    throw "WIFF/mzML $field mismatch at mzML row $($reference.index): $($native.$field) vs $($reference.$field)."
                }
            }
            $nativeLowerOffset = [double]$native.window_mz - [double]$native.window_mzlow
            $nativeUpperOffset = [double]$native.window_mzhigh - [double]$native.window_mz
            if ([math]::Abs($nativeLowerOffset - $nativeUpperOffset) -gt 0.001) { $asymmetricCount++ }
        }
        for ($skippedIndex = $rawCursor; $skippedIndex -lt $rawMs2.Count; $skippedIndex++) {
            $skipped = $rawMs2[$skippedIndex]
            $unmatchedRawScans.Add([pscustomobject]@{
                    index = $skipped.index
                    scan = $skipped.scan
                    retention_time_seconds = $skipped.rt
                })
        }

        $referenceWindows = @(Get-WindowKeys $referenceMs2)
        if ($parsedExpected.Count -gt 0 -and $referenceWindows.Count -ne $parsedExpected.Count) {
            throw "mzML has $($referenceWindows.Count) distinct windows; expected $($parsedExpected.Count): $referencePath"
        }
        $comparisonReports.Add([pscustomobject]@{
                reference = $referencePath
                raw_ms2_headers = $rawMs2.Count
                reference_ms2_headers = $referenceMs2.Count
                matched_scan_headers = $matchedCount
                raw_scans_missing_from_reference_count = $unmatchedRawScans.Count
                raw_scans_missing_from_reference = @($unmatchedRawScans)
                distinct_isolation_windows = $referenceWindows.Count
                asymmetric_offset_rows = $asymmetricCount
                max_retention_time_delta_seconds = $maxRetentionTimeDifference
                max_target_delta_mz = $maxTargetDifference
                max_lower_bound_delta_mz = $maxLowerDifference
                max_upper_bound_delta_mz = $maxUpperDifference
            })
        Write-Host "Matched $matchedCount of $($rawMs2.Count) source MS2 headers with $referencePath"
        Write-Host "  windows=$($referenceWindows.Count); asymmetric rows=$asymmetricCount; max deltas target/lower/upper=$maxTargetDifference/$maxLowerDifference/$maxUpperDifference Da"
        if ($unmatchedRawScans.Count -gt 0) {
            Write-Host "  source scans absent from mzML: $(@($unmatchedRawScans | ForEach-Object { $_.scan }) -join ', ')"
        }
    }

    $reportedWindows = if ($rawWindowKeys.Count -le 128) { $rawWindowKeys } else { @() }
    $report = [pscustomobject]@{
        raw_wiff = $RawWiffPath
        raw_spectra_headers = $rawHeaders.Count
        raw_ms2_headers = $rawMs2.Count
        raw_distinct_window_count = $rawWindowKeys.Count
        raw_distinct_windows = $reportedWindows
        expected_windows = $parsedExpected
        comparisons = @($comparisonReports)
        generated_utc = [DateTime]::UtcNow.ToString('o')
    }
    $reportPath = Join-Path $reportRoot "$( [System.IO.Path]::GetFileNameWithoutExtension($RawWiffPath) )-$runId.json"
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding utf8
    Write-Host "Public SCIEX isolation check passed. Report: $reportPath"
} finally {
    Close-ReaderProject
    if ($null -ne $process) { Stop-StreamfindMcp $process }
    Stop-Transcript | Out-Null
}
