[CmdletBinding()]
param(
    [string]$RawWiffPath = 'E:\example_files\raw_vendor_files\sciex\201023_Pac.wiff',
    [string]$MzmlReferencePath = 'E:\example_files\raw_vendor_files\sciex\as_mzML\201023_Pac (2)..mzML',
    [int]$ReferenceSampleNumber = 31,
    [string]$AnalysisName = '',
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [string]$NativePointsOutputPath = ''
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$RawWiffPath = (Resolve-Path -LiteralPath $RawWiffPath -ErrorAction Stop).Path
$MzmlReferencePath = (Resolve-Path -LiteralPath $MzmlReferencePath -ErrorAction Stop).Path
$serviceUri = $null
if (-not [Uri]::TryCreate($ServiceEndpoint, [UriKind]::Absolute, [ref]$serviceUri) -or
    $serviceUri.Scheme -notin @('http', 'https') -or
    $serviceUri.Host -notin @('127.0.0.1', 'localhost') -or
    $serviceUri.Port -lt 8791 -or $serviceUri.Port -gt 8890) {
    throw 'The packaged service endpoint must be local and use a worktree port from 8791 through 8890.'
}
$ServiceEndpoint = $serviceUri.AbsoluteUri.TrimEnd('/')

$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$executable = Join-Path $packageRoot 'bin\streamfind-mcp.exe'
$catalogue = Join-Path $packageRoot 'core\catalogue.duckdb'
$python = Join-Path $repoRoot '.venv\Scripts\python.exe'
$referenceDecoder = Join-Path $repoRoot 'scripts\dev\cpp\reader_mzml_reference.py'
foreach ($requiredFile in @($executable, $catalogue, $python, $referenceDecoder)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required packaged reader or reference decoder is missing: $requiredFile"
    }
}
if ([System.IO.Path]::GetExtension($RawWiffPath) -ine '.wiff' -or
    -not (Test-Path -LiteralPath ([System.IO.Path]::ChangeExtension($RawWiffPath, '.wiff.scan')) -PathType Leaf)) {
    throw "SCIEX WIFF and adjacent .wiff.scan sidecar are required: $RawWiffPath"
}

$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH
$env:STREAMFIND_CATALOGUE = $catalogue
$env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
$env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH

$runId = [Guid]::NewGuid().ToString('N')
$projectRoot = Join-Path $repoRoot 'tmp\projects'
$reportRoot = Join-Path $repoRoot 'tmp\reader-parity\sciex-mrm'
$logRoot = Join-Path $repoRoot 'tmp\logs'
New-Item -ItemType Directory -Force -Path $projectRoot, $reportRoot, $logRoot | Out-Null
$database = Join-Path $projectRoot "sciex-mrm-$runId.sf"
$mappingDatabase = $database
$referenceJson = Join-Path $reportRoot "reference-sample-$ReferenceSampleNumber-$runId.json"
$reportPath = Join-Path $reportRoot "public-sample-$ReferenceSampleNumber-$runId.json"
$transcriptPath = Join-Path $logRoot "sciex-mrm-$runId.log"
$process = $null
$projectOpen = $false
$script:requestId = 2
$issues = [System.Collections.Generic.List[string]]::new()

function Wait-SciexWorkflow {
    param([Parameter(Mandatory = $true)][string]$Database)
    $deadline = [DateTime]::UtcNow.AddMinutes(30)
    $state = ''
    do {
        Start-Sleep -Milliseconds 500
        $execution = Invoke-McpTool $process $script:requestId 'get_workflow_execution' @{ project_path = $Database }
        $script:requestId++
        $state = [string]$execution.state
        if ([DateTime]::UtcNow -gt $deadline) { throw "SCIEX MRM public workflow timed out: $Database" }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        throw "SCIEX MRM public workflow ended in '$state': $($execution | ConvertTo-Json -Depth 8 -Compress)"
    }
}

function Get-PublishedRows {
    param(
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$Producer,
        [Parameter(Mandatory = $true)][string]$Port,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$Limit = 10000
    )
    $published = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $Producer -and
            [string]$_.contract_id -eq $Port -and
            [string]$_.status -eq 'published'
        })
    if ($published.Count -ne 1) {
        throw "Expected one published result for producer $Producer output '$Port'; found $($published.Count)."
    }
    $rows = [System.Collections.Generic.List[object]]::new()
    $offset = 0
    do {
        $page = @(Invoke-McpTool $process $script:requestId 'request_result' @{
                project_path = $database
                result_id = [string]$published[0].result_id
                include_data = $true
                columns = $Columns
                limit = $Limit
                offset = $offset
            })
        $script:requestId++
        if ($page.Count -ne 1) { throw "Could not read $Producer/$Port at offset $offset." }
        if ([int]$page[0].returned_rows -gt 0 -and $null -eq $page[0].data) {
            throw "Published result $Producer/$Port had no data at offset $offset."
        }
        foreach ($row in @($page[0].data)) { $rows.Add($row) }
        if ([int]$page[0].returned_rows -eq 0 -and $page[0].has_more) {
            throw "Published result $Producer/$Port returned an empty page before completion."
        }
        $offset += [int]$page[0].returned_rows
    } while ($page[0].has_more)
    return ,$rows.ToArray()
}

function Get-SciexCatalogueSignature {
    param([Parameter(Mandatory = $true)][object[]]$Rows)
    return @($Rows | ForEach-Object {
            [pscustomobject]@{
                analysis_index = [int]$_.analysis_index
                source_analysis_number = [int]$_.source_analysis_number
                analysis = [string]$_.analysis
                file_name = [string]$_.file_name
                file_path = [string]$_.file_path
                file_dir = [string]$_.file_dir
                file_extension = [string]$_.file_extension
            } | ConvertTo-Json -Compress
        })
}

function Assert-SciexSummaryIdentity {
    param([Parameter(Mandatory = $true)][object[]]$Rows)
    $expectedName = [System.IO.Path]::GetFileName($RawWiffPath)
    $expectedDirectory = [System.IO.Path]::GetDirectoryName($RawWiffPath)
    $expectedExtension = [System.IO.Path]::GetExtension($RawWiffPath).ToLowerInvariant()
    foreach ($row in $Rows) {
        if ([string]$row.file_name -cne $expectedName -or
            [string]$row.file_path -ine $RawWiffPath -or
            [string]$row.file_dir -ine $expectedDirectory -or
            [string]$row.file_extension -cne $expectedExtension) {
            throw "SCIEX summary identity is inconsistent with the WIFF source: $($row | ConvertTo-Json -Compress)."
        }
    }
}

function Assert-SciexCatalogue {
    param([Parameter(Mandatory = $true)][object[]]$Rows)
    if ($Rows.Count -eq 0) { throw 'SCIEX public analysis catalogue is empty.' }
    $sourceNumbers = [System.Collections.Generic.List[int]]::new()
    $analysisNames = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    for ($index = 0; $index -lt $Rows.Count; $index++) {
        $analysisIndex = [int]$Rows[$index].analysis_index
        $sourceNumber = [int]$Rows[$index].source_analysis_number
        $analysisName = [string]$Rows[$index].analysis
        if ($analysisIndex -ne $index) {
            throw "SCIEX public catalogue index at row $index is $analysisIndex; expected contiguous zero-based order."
        }
        if ($sourceNumber -le 0) { throw "SCIEX catalogue row $index has invalid source sample number $sourceNumber." }
        if (-not $analysisNames.Add($analysisName)) { throw "SCIEX public catalogue repeats analysis name '$analysisName'." }
        $sourceNumbers.Add($sourceNumber)
    }
    for ($index = 1; $index -lt $sourceNumbers.Count; $index++) {
        if ($sourceNumbers[$index] -le $sourceNumbers[$index - 1]) {
            throw 'SCIEX source sample numbers are not strictly ascending and unique in the public catalogue.'
        }
    }
}

function Get-ReferenceValues {
    param(
        [Parameter(Mandatory = $true)][object]$Chromatogram,
        [Parameter(Mandatory = $true)][string]$Role
    )
    $arrays = @($Chromatogram.arrays | Where-Object { [string]$_.role -eq $Role })
    if ($arrays.Count -ne 1) {
        throw "Reference chromatogram '$($Chromatogram.id)' has $($arrays.Count) '$Role' arrays."
    }
    return ,@($arrays[0].values)
}

Start-Transcript -LiteralPath $transcriptPath | Out-Null
try {
    $pythonPath = (& $python -c 'import sys; print(sys.executable)').Trim()
    if (-not $pythonPath.Equals($python, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Unexpected Python interpreter for the repository decoder: $pythonPath"
    }
    & $python $referenceDecoder $MzmlReferencePath --output $referenceJson --compact
    if ($LASTEXITCODE -ne 0) { throw "Independent mzML decode failed ($LASTEXITCODE)." }
    $reference = Get-Content -LiteralPath $referenceJson -Raw | ConvertFrom-Json -Depth 100
    $sourceNames = @($reference.source_files | ForEach-Object { [string]$_.name })
    if ($sourceNames -notcontains [System.IO.Path]::GetFileName($RawWiffPath)) {
        throw "Reference source files do not identify $([System.IO.Path]::GetFileName($RawWiffPath)): $($sourceNames -join ', ')"
    }
    $referenceMrms = @($reference.chromatograms | Where-Object {
            [string]$_.type -eq 'SRM' -and
            [string]$_.id -match "sample=$ReferenceSampleNumber(?:\s|$)"
        })
    if ($referenceMrms.Count -eq 0) {
        throw "Reference mzML has no SRM chromatogram for WIFF sample $ReferenceSampleNumber."
    }
    $referenceMsChromatograms = @($reference.chromatograms | Where-Object {
            [string]$_.type -in @('TIC', 'BPC') -or
            ([string]$_.type -eq 'SRM' -and [string]$_.id -match "sample=$ReferenceSampleNumber(?:\s|$)")
        })
    $referenceNonMs = @($reference.chromatograms | Where-Object {
            [string]$_.type -notin @('TIC', 'BPC', 'SRM')
        })
    if ([int]$reference.summary.number_spectra -ne 0) {
        throw 'This SCIEX MRM reference was expected to contain chromatograms only.'
    }

    $process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process $script:requestId 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $script:requestId++
    $projectOpen = $true

    $workflow = @{
        metadata = @{
            name = 'Verify sciex mrm parity'
            description = 'Run the streamfind development workflow for verify sciex mrm parity.'
            schema_version = 3
            workflow_id = 'verify-sciex-mrm-parity'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($RawWiffPath) }; inputs = @{}; position = @{} }
        )
        connections = @()
    }
    $workflowInfo = Invoke-McpTool $process $script:requestId 'get_workflow' @{ project_path = $database }
    $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $process $script:requestId 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null
    $script:requestId++
    $validation = Invoke-McpTool $process $script:requestId 'validate_workflow' @{ project_path = $database; workflow = $workflow }
    $script:requestId++
    if (-not $validation.valid) { throw "SCIEX MRM workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)" }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null
    $script:requestId++
    Wait-SciexWorkflow $database

    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    $sourceSummaryRows = Get-PublishedRows $inventory '1' 'analyses_result' @(
        'analysis', 'analysis_index', 'source_analysis_number', 'file_name', 'file_path',
        'file_dir', 'file_extension', 'format',
        'number_spectra', 'number_chromatograms'
    ) 1000
    Assert-SciexCatalogue $sourceSummaryRows
    Assert-SciexSummaryIdentity $sourceSummaryRows
    $sourceHeaderRows = Get-PublishedRows $inventory '1' 'chromatograms_headers_result' @(
        'analysis', 'index', 'chromatogram_id', 'array_length', 'precursor_mz',
        'activation_ce', 'product_mz', 'chromatogram_type'
    )
    $nativeSampleHeaders = @($sourceHeaderRows | Where-Object {
            [string]$_.chromatogram_type -eq 'SRM' -and
            [string]$_.chromatogram_id -match "sample=$ReferenceSampleNumber(?:\s|$)"
        })
    if ($nativeSampleHeaders.Count -ne $referenceMrms.Count) {
        throw "Native source headers identify $($nativeSampleHeaders.Count) SRM traces for sample $ReferenceSampleNumber; mzML identifies $($referenceMrms.Count)."
    }
    $nativeAnalysisNames = @($nativeSampleHeaders | Select-Object -ExpandProperty analysis -Unique)
    if ($nativeAnalysisNames.Count -ne 1) {
        throw "WIFF sample $ReferenceSampleNumber maps to $($nativeAnalysisNames.Count) public analyses: $($nativeAnalysisNames -join ', ')."
    }
    $resolvedAnalysisName = [string]$nativeAnalysisNames[0]
    if (-not [string]::IsNullOrWhiteSpace($AnalysisName) -and $AnalysisName -ne $resolvedAnalysisName) {
        throw "Requested analysis '$AnalysisName' does not match sample $ReferenceSampleNumber public analysis '$resolvedAnalysisName'."
    }
    $AnalysisName = $resolvedAnalysisName
    $selectedSourceRows = @($sourceSummaryRows | Where-Object {
            [int]$_.source_analysis_number -eq $ReferenceSampleNumber -and
            [string]$_.analysis -eq $AnalysisName
        })
    if ($selectedSourceRows.Count -ne 1) {
        throw "WIFF sample $ReferenceSampleNumber maps to '$AnalysisName' through chromatogram headers but has $($selectedSourceRows.Count) matching public catalogue rows."
    }
    Write-Host "Native sample transition headers: $($nativeSampleHeaders | Select-Object index, chromatogram_id, precursor_mz, product_mz, activation_ce | ConvertTo-Json -Depth 5 -Compress)"
    if (@($sourceSummaryRows | Where-Object { [string]$_.analysis -eq $AnalysisName }).Count -ne 1) {
        throw "Sample $ReferenceSampleNumber trace headers map to '$AnalysisName', but no unique public summary row exists."
    }
    Write-Host "Mapped mzML sample $ReferenceSampleNumber to public WIFF analysis '$AnalysisName' using the native chromatogram IDs."
    foreach ($referenceTransition in $referenceMrms) {
        $nativeMatches = @($nativeSampleHeaders | Where-Object {
                [math]::Abs([double]$_.precursor_mz - [double]$referenceTransition.precursor_mz) -le 0.01 -and
                [math]::Abs([double]$_.product_mz - [double]$referenceTransition.product_mz) -le 0.01 -and
                [math]::Abs([double]$_.activation_ce - [double]$referenceTransition.collision_energy) -le 0.01
            })
        if ($nativeMatches.Count -ne 1) {
            throw "Sample $ReferenceSampleNumber transition '$($referenceTransition.id)' maps to $($nativeMatches.Count) native headers."
        }
    }

    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $mappingDatabase } | Out-Null
    $script:requestId++
    $projectOpen = $false
    foreach ($target in @($mappingDatabase, [System.IO.Path]::ChangeExtension($mappingDatabase, '.data'))) {
        $fullTarget = [System.IO.Path]::GetFullPath($target)
        if (-not $fullTarget.StartsWith([System.IO.Path]::GetFullPath($projectRoot).TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove a SCIEX mapping project outside tmp\projects: $fullTarget"
        }
        Remove-Item -LiteralPath $fullTarget -Force -Recurse -ErrorAction SilentlyContinue
    }
    $database = Join-Path $projectRoot "sciex-mrm-extract-$runId.sf"
    Invoke-McpTool $process $script:requestId 'create' @{ project_path = $database; plugin = 'mass_spec' } | Out-Null
    $script:requestId++
    $projectOpen = $true

    $workflow = @{
        metadata = @{
            name = 'Verify sciex mrm parity'
            description = 'Run the streamfind development workflow for verify sciex mrm parity.'
            schema_version = 3
            workflow_id = 'verify-sciex-mrm-parity'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($RawWiffPath) }; inputs = @{}; position = @{} },
            @{ id = 2; operation = 'mass_spec.chromatograms.get_chromatograms_headers'; parameters = @{ analysis_names = @($AnalysisName); indices = @() }; inputs = @{}; position = @{} },
            @{ id = 3; operation = 'mass_spec.base.get_raw_chromatograms'; parameters = @{ analysis_names = @($AnalysisName); indices = @() }; inputs = @{}; position = @{} }
        )
        connections = @(
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' },
            @{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = 2; target_port = 'chromatograms_headers_result' },
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 3; target_port = 'analyses_result' },
            @{ source_operation = 2; source_port = 'chromatograms_headers_result'; target_operation = 3; target_port = 'chromatograms_headers_result' }
        )
    }
    $workflowInfo = Invoke-McpTool $process $script:requestId 'get_workflow' @{ project_path = $database }
    $script:requestId++
    $workflow.metadata.definition_revision = [int]$workflowInfo.metadata.definition_revision
    Invoke-McpTool $process $script:requestId 'set_workflow' @{ project_path = $database; workflow = $workflow } | Out-Null
    $script:requestId++
    $validation = Invoke-McpTool $process $script:requestId 'validate_workflow' @{ project_path = $database; workflow = $workflow }
    $script:requestId++
    if (-not $validation.valid) { throw "SCIEX MRM extraction workflow validation failed: $($validation | ConvertTo-Json -Depth 8 -Compress)" }
    Invoke-McpTool $process $script:requestId 'run_workflow' @{ project_path = $database } | Out-Null
    $script:requestId++
    Wait-SciexWorkflow $database
    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    foreach ($required in @(
            @{ producer = '1'; port = 'analyses_result' },
            @{ producer = '1'; port = 'chromatograms_headers_result' },
            @{ producer = '2'; port = 'chromatograms_headers_result' },
            @{ producer = '3'; port = 'chromatograms_result' }
        )) {
        $published = @($inventory | Where-Object {
                [string]$_.producer_instance -eq $required.producer -and
                [string]$_.contract_id -eq $required.port -and
                [string]$_.status -eq 'published'
            })
        if ($published.Count -ne 1) { throw "Missing public SCIEX result $($required.producer)/$($required.port)." }
    }

    $preReopenSummaryRows = Get-PublishedRows $inventory '1' 'analyses_result' @(
        'analysis', 'analysis_index', 'source_analysis_number', 'file_name', 'file_path',
        'file_dir', 'file_extension', 'format',
        'number_spectra', 'number_chromatograms'
    ) 1000
    Assert-SciexCatalogue $preReopenSummaryRows
    Assert-SciexSummaryIdentity $preReopenSummaryRows
    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
    $script:requestId++
    $projectOpen = $false
    $inventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    $projectOpen = $true

    $summaryRows = Get-PublishedRows $inventory '1' 'analyses_result' @(
        'analysis', 'analysis_index', 'source_analysis_number', 'file_name', 'file_path',
        'file_dir', 'file_extension', 'format',
        'number_spectra', 'number_chromatograms'
    ) 1000
    Assert-SciexCatalogue $summaryRows
    Assert-SciexSummaryIdentity $summaryRows
    $beforeReopenSignature = @(Get-SciexCatalogueSignature $preReopenSummaryRows)
    $afterReopenSignature = @(Get-SciexCatalogueSignature $summaryRows)
    if (($beforeReopenSignature -join "`n") -cne ($afterReopenSignature -join "`n")) {
        throw 'SCIEX analysis order, names, or source sample identifiers changed across project reopen.'
    }
    $selectedSummary = @($summaryRows | Where-Object { [string]$_.analysis -eq $AnalysisName })
    if ($selectedSummary.Count -ne 1) {
        $available = @($summaryRows | ForEach-Object { [string]$_.analysis })
        throw "Expected one WIFF analysis '$AnalysisName' for sample $ReferenceSampleNumber. Available analyses: $($available -join ', ')"
    }
    if ([int]$selectedSummary[0].number_spectra -ne 0) {
        $issues.Add("Selected native sample reports $($selectedSummary[0].number_spectra) spectra; expected an MRM-only entry.")
    }

    $publicHeaders = Get-PublishedRows $inventory '2' 'chromatograms_headers_result' @(
        'analysis', 'index', 'chromatogram_id', 'array_length', 'polarity', 'precursor_mz',
        'activation_ce', 'product_mz', 'signal_type', 'chromatogram_type', 'detector', 'channel',
        'units', 'start_time', 'end_time'
    )
    $publicPoints = Get-PublishedRows $inventory '3' 'chromatograms_result' @(
        'analysis', 'index', 'chromatogram_id', 'signal_type', 'chromatogram_type', 'detector',
        'channel', 'units', 'rt', 'raw_intensity', 'intensity'
    )
    if (-not [string]::IsNullOrWhiteSpace($NativePointsOutputPath)) {
        $fullPointsPath = [System.IO.Path]::GetFullPath((Join-Path $reportRoot $NativePointsOutputPath))
        if (-not $fullPointsPath.StartsWith([System.IO.Path]::GetFullPath($reportRoot).TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Native point diagnostics must be written under tmp\reader-parity\sciex-mrm: $fullPointsPath"
        }
        $publicPoints | Select-Object index, chromatogram_id, rt, raw_intensity |
            ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $fullPointsPath -Encoding utf8
    }
    if (@($publicHeaders | Where-Object { [string]$_.analysis -eq $AnalysisName }).Count -ne $publicHeaders.Count) {
        $issues.Add('The selected SCIEX result contains chromatogram headers from another analysis.')
    }
    if (@($publicHeaders | Where-Object { [string]$_.chromatogram_type -eq 'SRM' }).Count -ne $referenceMrms.Count) {
        $issues.Add("Native SRM header count $(@($publicHeaders | Where-Object { [string]$_.chromatogram_type -eq 'SRM' }).Count) differs from reference sample-$ReferenceSampleNumber count $($referenceMrms.Count).")
    }
    if ([int]$selectedSummary[0].number_chromatograms -ne $publicHeaders.Count) {
        $issues.Add("Summary chromatogram count $($selectedSummary[0].number_chromatograms) differs from public header count $($publicHeaders.Count).")
    }

    $comparisonRows = [System.Collections.Generic.List[object]]::new()
    $usedReferenceIds = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($header in $publicHeaders) {
        $type = [string]$header.chromatogram_type
        if ($type -notin @('TIC', 'BPC', 'SRM')) {
            $issues.Add("Unexpected native SCIEX trace type '$type' at index $($header.index).")
            continue
        }
        if ($type -eq 'SRM') {
            $referenceMatches = @($referenceMrms | Where-Object {
                    [math]::Abs([double]$_.precursor_mz - [double]$header.precursor_mz) -le 0.01 -and
                    [math]::Abs([double]$_.product_mz - [double]$header.product_mz) -le 0.01 -and
                    [math]::Abs([double]$_.collision_energy - [double]$header.activation_ce) -le 0.01
                })
        } else {
            $referenceMatches = @($referenceMsChromatograms | Where-Object { [string]$_.type -eq $type })
        }
        if ($referenceMatches.Count -ne 1) {
            $issues.Add("Could not uniquely map public $type index $($header.index) to an mzML reference trace; matches=$($referenceMatches.Count).")
            continue
        }
        $referenceChromatogram = $referenceMatches[0]
        if (-not $usedReferenceIds.Add([string]$referenceChromatogram.id)) {
            $issues.Add("More than one public trace maps to reference '$($referenceChromatogram.id)'.")
            continue
        }
        $referenceTimes = [double[]](Get-ReferenceValues $referenceChromatogram 'time')
        $referenceIntensities = [double[]](Get-ReferenceValues $referenceChromatogram 'intensity')
        $points = @($publicPoints | Where-Object { [int]$_.index -eq [int]$header.index } | Sort-Object { [double]$_.rt })
        if ($referenceTimes.Count -ne $referenceIntensities.Count) {
            $issues.Add("Reference '$($referenceChromatogram.id)' time/intensity lengths differ.")
        }
        if ($null -ne $header.array_length -and [int]$header.array_length -ge 0 -and [int]$header.array_length -ne $points.Count) {
            $issues.Add("Trace '$($header.chromatogram_id)' header length $($header.array_length) differs from its $($points.Count) public points.")
        }
        $maxTimeError = 0.0
        $maxIntensityError = 0.0
        $maxRelativeIntensityError = 0.0
        $intensityMismatchCount = 0
        $firstIntensityMismatch = $null
        $maximumErrorExample = $null
        $ordinalCount = [math]::Min($points.Count, [math]::Min($referenceTimes.Count, $referenceIntensities.Count))
        $ordinalIntensityMismatchCount = 0
        $ordinalMaximumIntensityError = 0.0
        $ordinalFirstIntensityMismatch = $null
        $ordinalSamples = [System.Collections.Generic.List[object]]::new()
        for ($ordinal = 0; $ordinal -lt $ordinalCount; $ordinal++) {
            $nativeIntensity = [double]$points[$ordinal].raw_intensity
            $referenceIntensity = $referenceIntensities[$ordinal]
            $ordinalIntensityError = [math]::Abs($nativeIntensity - $referenceIntensity)
            $ordinalMaximumIntensityError = [math]::Max($ordinalMaximumIntensityError, $ordinalIntensityError)
            $ordinalTolerance = [math]::Max(0.02, [math]::Abs($referenceIntensity) * 1e-5)
            if ($ordinalIntensityError -gt $ordinalTolerance) {
                $ordinalIntensityMismatchCount++
                if ($null -eq $ordinalFirstIntensityMismatch) {
                    $ordinalFirstIntensityMismatch = [pscustomobject]@{
                        ordinal = $ordinal
                        public_time_seconds = [double]$points[$ordinal].rt
                        reference_time_seconds = $referenceTimes[$ordinal]
                        native_intensity = $nativeIntensity
                        reference_intensity = $referenceIntensity
                        absolute_error = $ordinalIntensityError
                    }
                }
            }
            if ($ordinalSamples.Count -lt 8) {
                $ordinalSamples.Add([pscustomobject]@{
                    ordinal = $ordinal
                    public_time_seconds = [double]$points[$ordinal].rt
                    reference_time_seconds = $referenceTimes[$ordinal]
                    native_intensity = $nativeIntensity
                    reference_intensity = $referenceIntensity
                })
            }
        }
        $alignmentSamples = [System.Collections.Generic.List[object]]::new()
        $matchedCount = 0
        $publicOnlyTimes = [System.Collections.Generic.List[double]]::new()
        $referenceOnlyTimes = [System.Collections.Generic.List[double]]::new()
        $referenceOnlyIndices = [System.Collections.Generic.List[int]]::new()
        $publicIndex = 0
        $referenceIndex = 0
        while ($publicIndex -lt $points.Count -and $referenceIndex -lt [math]::Min($referenceTimes.Count, $referenceIntensities.Count)) {
            $publicTime = [double]$points[$publicIndex].rt
            $referenceTime = $referenceTimes[$referenceIndex]
            $timeError = [math]::Abs($publicTime - $referenceTime)
            if ($timeError -le 0.01) {
                $intensityError = [math]::Abs([double]$points[$publicIndex].raw_intensity - $referenceIntensities[$referenceIndex])
                $relativeError = if ([math]::Abs($referenceIntensities[$referenceIndex]) -gt 0) {
                    $intensityError / [math]::Abs($referenceIntensities[$referenceIndex])
                } else { $intensityError }
                $maxTimeError = [math]::Max($maxTimeError, $timeError)
                $maxIntensityError = [math]::Max($maxIntensityError, $intensityError)
                $maxRelativeIntensityError = [math]::Max($maxRelativeIntensityError, $relativeError)
                $matchedCount++
                $intensityTolerance = [math]::Max(0.02, [math]::Abs($referenceIntensities[$referenceIndex]) * 1e-5)
                if ($intensityError -gt $intensityTolerance) {
                    $intensityMismatchCount++
                    $mismatchExample = [pscustomobject]@{
                        time_seconds = $publicTime
                        native_intensity = [double]$points[$publicIndex].raw_intensity
                        reference_intensity = $referenceIntensities[$referenceIndex]
                        absolute_error = $intensityError
                        tolerance = $intensityTolerance
                    }
                    if ($null -eq $firstIntensityMismatch) { $firstIntensityMismatch = $mismatchExample }
                    if ($null -eq $maximumErrorExample -or $intensityError -gt $maximumErrorExample.absolute_error) {
                        $maximumErrorExample = $mismatchExample
                    }
                }
                if ($alignmentSamples.Count -lt 8) {
                    $alignmentSamples.Add([pscustomobject]@{
                            time_seconds = $publicTime
                            native_intensity = [double]$points[$publicIndex].raw_intensity
                            reference_intensity = $referenceIntensities[$referenceIndex]
                        })
                }
                $publicIndex++
                $referenceIndex++
            } elseif ($publicTime -lt $referenceTime) {
                $publicOnlyTimes.Add($publicTime)
                $publicIndex++
            } else {
                $referenceOnlyTimes.Add($referenceTime)
                $referenceOnlyIndices.Add($referenceIndex)
                $referenceIndex++
            }
        }
        while ($publicIndex -lt $points.Count) {
            $publicOnlyTimes.Add([double]$points[$publicIndex].rt)
            $publicIndex++
        }
        while ($referenceIndex -lt $referenceTimes.Count) {
            $referenceOnlyTimes.Add([double]$referenceTimes[$referenceIndex])
            $referenceOnlyIndices.Add($referenceIndex)
            $referenceIndex++
        }
        $trailingReferenceZeroPaddingCount = 0
        $referenceOnlyPointsAreTrailingZeros = $referenceOnlyTimes.Count -gt 0 -and $publicOnlyTimes.Count -eq 0 -and $points.Count -gt 0
        if ($referenceOnlyPointsAreTrailingZeros) {
            foreach ($referenceOnlyIndex in $referenceOnlyIndices) {
                if ($referenceTimes[$referenceOnlyIndex] -le ([double]$points[-1].rt + 0.01) -or
                    $referenceIntensities[$referenceOnlyIndex] -ne 0.0) {
                    $referenceOnlyPointsAreTrailingZeros = $false
                    break
                }
            }
        }
        if ($referenceOnlyPointsAreTrailingZeros) {
            $trailingReferenceZeroPaddingCount = $referenceOnlyTimes.Count
        } elseif ($publicOnlyTimes.Count -gt 0 -or $referenceOnlyTimes.Count -gt 0) {
            $nativeOnlyPreview = @($publicOnlyTimes.ToArray() | Select-Object -First 5) -join ', '
            $referenceOnlyPreview = @($referenceOnlyTimes.ToArray() | Select-Object -First 5) -join ', '
            $issues.Add("Trace '$($header.chromatogram_id)' unmatched time points after 0.01-second alignment: native=$($publicOnlyTimes.Count) [$nativeOnlyPreview], reference=$($referenceOnlyTimes.Count) [$referenceOnlyPreview].")
        }
        if ($intensityMismatchCount -gt 0) {
            $issues.Add("Trace '$($header.chromatogram_id)' has $intensityMismatchCount aligned intensity mismatches; first=$($firstIntensityMismatch | ConvertTo-Json -Compress -Depth 4).")
        }
        if ($matchedCount -eq 0 -and $points.Count -gt 0 -and $referenceTimes.Count -gt 0) {
            $maxTimeError = [math]::Abs([double]$points[0].rt - $referenceTimes[0])
        }
        $comparisonRows.Add([pscustomobject]@{
                public_index = [int]$header.index
                public_id = [string]$header.chromatogram_id
                type = $type
                precursor_mz = $header.precursor_mz
                product_mz = $header.product_mz
                collision_energy = $header.activation_ce
                public_point_count = $points.Count
                reference_id = [string]$referenceChromatogram.id
                reference_point_count = $referenceTimes.Count
                matched_point_count = $matchedCount
                reference_trailing_zero_padding_count = $trailingReferenceZeroPaddingCount
                intensity_mismatch_count = $intensityMismatchCount
                first_intensity_mismatch = $firstIntensityMismatch
                maximum_error_example = $maximumErrorExample
                ordinal_point_count = $ordinalCount
                ordinal_intensity_mismatch_count = $ordinalIntensityMismatchCount
                ordinal_maximum_absolute_intensity_error = $ordinalMaximumIntensityError
                ordinal_first_intensity_mismatch = $ordinalFirstIntensityMismatch
                ordinal_initial_points = @($ordinalSamples.ToArray())
                initial_aligned_points = @($alignmentSamples.ToArray())
                native_only_times_seconds = @($publicOnlyTimes.ToArray())
                reference_only_times_seconds = @($referenceOnlyTimes.ToArray())
                public_first_time_seconds = if ($points.Count -gt 0) { [double]$points[0].rt } else { $null }
                reference_first_time_seconds = if ($referenceTimes.Count -gt 0) { $referenceTimes[0] } else { $null }
                public_last_time_seconds = if ($points.Count -gt 0) { [double]$points[-1].rt } else { $null }
                reference_last_time_seconds = if ($referenceTimes.Count -gt 0) { $referenceTimes[-1] } else { $null }
                maximum_time_error_seconds = $maxTimeError
                maximum_absolute_intensity_error = $maxIntensityError
                maximum_relative_intensity_error = $maxRelativeIntensityError
            })
    }
    $unmatchedReferences = @($referenceMsChromatograms | Where-Object { -not $usedReferenceIds.Contains([string]$_.id) })
    if ($unmatchedReferences.Count -gt 0) {
        $issues.Add("Unmatched MS reference traces: $(($unmatchedReferences | ForEach-Object id) -join ', ').")
    }
    $projectReopenEvidence = [pscustomobject]@{
        summary_rows = $summaryRows.Count
        catalogue_order_stable_after_reopen = $true
        catalogue_analysis_indices = @($summaryRows | ForEach-Object { [int]$_.analysis_index })
        catalogue_source_analysis_numbers = @($summaryRows | ForEach-Object { [int]$_.source_analysis_number })
        public_header_rows = $publicHeaders.Count
        public_point_rows = $publicPoints.Count
        selected_analysis = [string]$selectedSummary[0].analysis
        selected_analysis_index = [int]$selectedSummary[0].analysis_index
        selected_source_analysis_number = [int]$selectedSummary[0].source_analysis_number
        selected_native_chromatograms = [int]$selectedSummary[0].number_chromatograms
    }
    $report = [pscustomobject]@{
        source_wiff = $RawWiffPath
        reference_mzml = $MzmlReferencePath
        reference_source_files = $sourceNames
        reference_sample_number = $ReferenceSampleNumber
        selected_analysis = $AnalysisName
        reference_spectra = [int]$reference.summary.number_spectra
        reference_chromatogram_count = [int]$reference.summary.number_chromatograms
        reference_ms_chromatogram_count = $referenceMsChromatograms.Count
        reference_non_ms_traces = @($referenceNonMs | ForEach-Object { $_.id })
        project_reopen = $projectReopenEvidence
        comparisons = @($comparisonRows.ToArray())
        issues = @($issues.ToArray())
        passed = ($issues.Count -eq 0)
        generated_utc = [DateTime]::UtcNow.ToString('o')
    }
    $report | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $reportPath -Encoding utf8
    foreach ($comparison in $comparisonRows) {
        Write-Host "  $($comparison.type) index=$($comparison.public_index): points=$($comparison.public_point_count), max RT delta=$($comparison.maximum_time_error_seconds) s, max intensity delta=$($comparison.maximum_absolute_intensity_error)"
    }
    Write-Host "SCIEX sample $ReferenceSampleNumber public chromatogram check passed=$($report.passed); native headers=$($publicHeaders.Count), points=$($publicPoints.Count); non-MS reference traces=$($referenceNonMs.Count)."
    Write-Host "  Project reopen preserved the ordered $($summaryRows.Count)-analysis catalogue, $($publicHeaders.Count) selected headers, and $($publicPoints.Count) selected points."
    Write-Host "  Report: $reportPath"
    if (-not $report.passed) { throw "SCIEX MRM parity mismatches were recorded in $reportPath" }
} finally {
    if ($null -ne $process) {
        try {
            if ($projectOpen -and -not $process.HasExited -and (Test-Path -LiteralPath $database)) {
                Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
                $script:requestId++
            }
        } catch {
            Write-Warning "Could not close SCIEX MRM reader project cleanly: $($_.Exception.Message)"
        }
        Stop-StreamfindMcp $process
    }
    foreach ($target in @(
            $database,
            [System.IO.Path]::ChangeExtension($database, '.data'),
            $mappingDatabase,
            [System.IO.Path]::ChangeExtension($mappingDatabase, '.data')
        )) {
        $fullTarget = [System.IO.Path]::GetFullPath($target)
        if (-not $fullTarget.StartsWith([System.IO.Path]::GetFullPath($projectRoot).TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove a SCIEX MRM artifact outside tmp\projects: $fullTarget"
        }
        Remove-Item -LiteralPath $fullTarget -Force -Recurse -ErrorAction SilentlyContinue
    }
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    $env:PATH = $previousPath
    Stop-Transcript | Out-Null
}
