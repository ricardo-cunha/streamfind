[CmdletBinding()]
param(
    [ValidateSet('Shimadzu', 'Sciex', 'AgilentChemstation', 'AgilentMassHunter', 'AgilentQtof', 'AgilentIms', 'Thermo')]
    [string]$Vendor = 'Shimadzu',
    [string]$InputPath = '',
    [string[]]$AnalysisNames = @(),
    [string]$ExpectedAnalysisName = '',
    [string]$ExpectedTimestamp = '',
    [string]$SpectrumIndices = '',
    [switch]$AllowNoChromatograms,
    [switch]$IncludeAllSpectrumHeaders,
    [string]$ExportSpectrumPath = '',
    [switch]$ExpectChromatogramOnly,
    [switch]$RequireMic,
    [switch]$VerifyTxtSourcePoints,
    [string]$ExportChromatogramsPath = '',
    [switch]$Packaged,
    [string]$ServiceEndpoint = 'http://127.0.0.1:8791',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$vendorRoot = Get-StreamfindVendorRoot
$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$packageRoot = Join-Path $repoRoot 'tmp\packaged_build'
$previousCatalogue = $env:STREAMFIND_CATALOGUE
$previousEndpoint = $env:STREAMFIND_SERVICE_ENDPOINT
$previousPath = $env:PATH

if (-not $InputPath) {
    switch ($Vendor) {
        'Shimadzu' {
            $InputPath = Join-Path $vendorRoot 'shimadzu\karl.lcd'
        }
        'Sciex' {
            $InputPath = (Get-ChildItem -LiteralPath (Join-Path $vendorRoot 'sciex') -Recurse -File -Filter '*.wiff' | Select-Object -First 1).FullName
        }
        'AgilentChemstation' {
            $InputPath = (Get-ChildItem -LiteralPath (Join-Path $vendorRoot 'agilent_chemstation') -Recurse -Directory -Filter '*.D' | Select-Object -First 1).FullName
        }
        'AgilentMassHunter' {
            $InputPath = (Get-ChildItem -LiteralPath (Join-Path $vendorRoot 'agilent_mass_hunter') -Recurse -Directory -Filter '*.d' | Select-Object -First 1).FullName
        }
        'AgilentQtof' {
            $InputPath = Join-Path $vendorRoot 'agilent_mass_hunter\020_Aceton_Uracil_Mix1_01-r001.d'
        }
        'AgilentIms' {
            $InputPath = Join-Path $vendorRoot 'agilent_mass_hunter\ion_mobility\mix1.d'
        }
        'Thermo' {
            $InputPath = (Get-ChildItem -LiteralPath (Join-Path $vendorRoot 'thermo') -Recurse -File -Filter '*.raw' | Select-Object -First 1).FullName
        }
    }
}
if ([string]::IsNullOrWhiteSpace($InputPath) -or -not (Test-Path $InputPath)) {
    throw "No $Vendor fixture was found under $vendorRoot"
}
$InputPath = (Resolve-Path $InputPath).Path
$selectedAnalysisNames = @($AnalysisNames)
if ($Vendor -eq 'AgilentChemstation') {
    $msStreams = @(Get-ChildItem -LiteralPath $InputPath -File | Where-Object { $_.Name -match '^(?i:MSD\d+|DATA)\.MS$' })
    if ($msStreams.Count -gt 1 -and $selectedAnalysisNames.Count -eq 0) {
        throw 'This ChemStation .D contains multiple MS streams. Pass -AnalysisNames with one exact analysis name (for example, "001-D2F-B1-Flush_MSD2") so spectrum indices remain unambiguous.'
    }
}
$polarityPath = $InputPath.Replace('/', '\').ToLowerInvariant()
$requestedPolarity = if ($polarityPath -match '(?:^|[\\_-])(?:neg|negative)(?:[\\_.-]|$)') { -1 } else { 1 }
$spectrumHeaderParameters = @{ analysis_names = $selectedAnalysisNames }
$rawSpectrumParameters = @{ analysis_names = $selectedAnalysisNames; polarity = $requestedPolarity; min_intensity_ms1 = 0; min_intensity_ms2 = 0 }
$selectedIndices = @()
if (-not $ExpectChromatogramOnly) {
    $spectrumHeaderParameters.indices = @(0)
    $rawSpectrumParameters.indices = @(0)
}
if ($Vendor -in @('AgilentMassHunter', 'AgilentQtof')) {
    $acqMethod = Join-Path $InputPath 'AcqData\AcqMethod.xml'
    if (Test-Path $acqMethod -PathType Leaf) {
        $methodText = Get-Content -LiteralPath $acqMethod -Raw
        $polarityMatch = [regex]::Match($methodText, '(?is)ionPolarity.*?(?:&lt;Value&gt;|<Value>)(?<value>[^<&]+)')
        if ($polarityMatch.Success) {
            $requestedPolarity = if ($polarityMatch.Groups['value'].Value -match 'Negative') { -1 } else { 1 }
        }
    }
}
if (-not [string]::IsNullOrWhiteSpace($SpectrumIndices)) {
    if ($ExpectChromatogramOnly) {
        throw '-SpectrumIndices cannot be combined with chromatogram-only mode.'
    }
    try {
        $parsedIndices = [System.Collections.Generic.List[int]]::new()
        foreach ($token in ($SpectrumIndices -split '[,; ]+' | Where-Object { $_ })) {
            if ($token -match '^(?<first>\d+)-(?<last>\d+)$') {
                $first = [int]::Parse($Matches['first'])
                $last = [int]::Parse($Matches['last'])
                if ($last -lt $first) { throw "Range end is smaller than its start: $token" }
                for ($index = $first; $index -le $last; $index++) { $parsedIndices.Add($index) }
            } else {
                $parsedIndices.Add([int]::Parse($token))
            }
        }
        $selectedIndices = @($parsedIndices)
    } catch {
        throw "SpectrumIndices must contain non-negative integers or inclusive ranges separated by commas, semicolons, or spaces: $SpectrumIndices. $($_.Exception.Message)"
    }
    if ($selectedIndices.Count -eq 0 -or @($selectedIndices | Where-Object { $_ -lt 0 }).Count -gt 0 -or
        @($selectedIndices | Select-Object -Unique).Count -ne $selectedIndices.Count) {
        throw 'SpectrumIndices must contain unique non-negative indices.'
    }
    $spectrumHeaderParameters.indices = $selectedIndices
    $rawSpectrumParameters.indices = $selectedIndices
}
if ($IncludeAllSpectrumHeaders) {
    if ($ExpectChromatogramOnly -or $Vendor -eq 'AgilentIms') {
        throw '-IncludeAllSpectrumHeaders cannot be combined with chromatogram-only mode or the Agilent IMS fixed-index check.'
    }
    $spectrumHeaderParameters.indices = @()
}
if ($Vendor -eq 'AgilentIms') {
    $imsFrameMethod = Join-Path $InputPath 'AcqData\IMSFrameMeth.xml'
    if (Test-Path $imsFrameMethod -PathType Leaf) {
        [xml]$methodDocument = Get-Content -LiteralPath $imsFrameMethod -Raw
        $polarityNode = $methodDocument.SelectSingleNode('/FrameMethods/FrameMethod[1]/IonPolarity')
        $firstMethodPolarity = if ($null -ne $polarityNode) { [string]$polarityNode.InnerText } else { '' }
        $requestedPolarity = switch ($firstMethodPolarity) {
            '0' { 1 }
            '1' { -1 }
            default { 0 }
        }
        $rawSpectrumParameters.polarity = $requestedPolarity
    }
    if ($selectedIndices.Count -gt 0) {
        $spectrumHeaderParameters.indices = $selectedIndices
        $rawSpectrumParameters.indices = $selectedIndices
    } else {
        $spectrumHeaderParameters.indices = @(0, 379990, 760026)
        $rawSpectrumParameters.indices = @(0)
    }
}
if (-not $SkipBuild) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'scripts\build\cpp\build-cpp.ps1') -Clean -Config Release
    if ($LASTEXITCODE -ne 0) { throw "C++ build failed ($LASTEXITCODE)" }
}

function Wait-ReaderWorkflow {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][string]$Database
    )
    $deadline = [DateTime]::UtcNow.AddMinutes(20)
    $lastState = ''
    $connectionFailures = 0
    do {
        Start-Sleep -Milliseconds 500
        try {
            $snapshot = Invoke-McpTool $Process $script:requestId 'get_workflow_execution' @{ project_path = $Database }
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
        $script:requestId++
        $state = [string]$snapshot.state
        if ($state -ne $lastState) {
            Write-Host "  $Vendor workflow state=$state"
            $lastState = $state
        }
        if ([DateTime]::UtcNow -gt $deadline) {
            throw "$Vendor reader workflow timed out for $Database"
        }
    } while ($state -in @('queued', 'running', 'cancelling'))
    if ($state -ne 'completed') {
        throw "$Vendor reader workflow ended in state '$state': $($snapshot | ConvertTo-Json -Depth 8 -Compress)"
    }
}

function Get-PublishedResultData {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][string]$Database,
        [Parameter(Mandatory = $true)][object[]]$Inventory,
        [Parameter(Mandatory = $true)][string]$ProducerInstance,
        [Parameter(Mandatory = $true)][string]$OutputPort,
        [Parameter(Mandatory = $true)][string[]]$Columns,
        [int]$Limit = 10000,
        [object[]]$Filters = @(),
        [int]$Offset = 0
    )
    $matches = @($Inventory | Where-Object {
            [string]$_.producer_instance -eq $ProducerInstance -and
            [string]$_.contract_id -eq $OutputPort -and
            [string]$_.status -eq 'published'
        })
    if ($matches.Count -ne 1) {
        throw "Expected one published result for operation $ProducerInstance output $OutputPort; found $($matches.Count)."
    }
    $selector = @{
        project_path = $Database
        result_id = [string]$matches[0].result_id
        include_data = $true
        columns = $Columns
        limit = $Limit
        offset = $Offset
    }
    if ($Filters.Count -gt 0) {
        $selector.filters = $Filters
    }
    $result = @(Invoke-McpTool $Process $script:requestId 'request_result' $selector)
    $script:requestId++
    if ($result.Count -ne 1 -or $null -eq $result[0].data) {
        throw "Could not read published result for operation $ProducerInstance output $OutputPort."
    }
    return $result[0]
}

function Read-ShimadzuTxtChromatograms {
    param([Parameter(Mandatory = $true)][string]$Path)

    $lines = Get-Content -LiteralPath $Path
    $blocks = [System.Collections.Generic.List[object]]::new()
    for ($lineIndex = 0; $lineIndex -lt $lines.Count; $lineIndex++) {
        $section = $lines[$lineIndex].Trim()
        $isMs = $section -eq '[MS Chromatogram]'
        $isLc = $section.StartsWith('[LC Chromatogram(', [StringComparison]::OrdinalIgnoreCase)
        $isStatus = $section.StartsWith('[LC Status Trace(', [StringComparison]::OrdinalIgnoreCase)
        if (-not ($isMs -or $isLc -or $isStatus)) { continue }

        $id = $section
        if ($isLc -or $isStatus) {
            $open = $section.IndexOf('(')
            $close = $section.LastIndexOf(')')
            if ($open -ge 0 -and $close -gt $open) { $id = $section.Substring($open + 1, $close - $open - 1) }
        }
        $multiplier = [single]1
        $declaredPoints = -1
        $inData = $false
        $points = [System.Collections.Generic.List[object]]::new()
        for ($lineIndex++; $lineIndex -lt $lines.Count; $lineIndex++) {
            $row = $lines[$lineIndex].Trim()
            if ($row.StartsWith('[')) { $lineIndex--; break }
            if ([string]::IsNullOrWhiteSpace($row)) { continue }
            if (-not $inData) {
                if ($row.StartsWith('R.Time', [StringComparison]::OrdinalIgnoreCase)) {
                    $inData = $true
                    continue
                }
                if ($isMs -and $row.StartsWith('m/z', [StringComparison]::OrdinalIgnoreCase)) {
                    $fields = $row -split "`t"
                    if ($fields.Count -gt 1) { $id = $fields[1].Trim() }
                }
                if ($row -match '^# of Points\s+(\d+)') { $declaredPoints = [int]$Matches[1] }
                if (($isLc -or $isStatus) -and $row -match '^Intensity Multiplier\s+([^\s]+)') {
                    $parsedMultiplier = [single]0
                    if ([single]::TryParse($Matches[1], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$parsedMultiplier)) {
                        $multiplier = $parsedMultiplier
                    }
                }
                continue
            }

            $values = $row -split '[,;\t\s]+'
            if ($values.Count -lt 2) { continue }
            $timeMinutes = [single]0
            $intensity = [single]0
            $style = [Globalization.NumberStyles]::Float
            $culture = [Globalization.CultureInfo]::InvariantCulture
            if (-not [single]::TryParse($values[0], $style, $culture, [ref]$timeMinutes) -or
                -not [single]::TryParse($values[1], $style, $culture, [ref]$intensity)) { continue }
            if ($isLc -or $isStatus) { $intensity = [single]($intensity * $multiplier) }
            $timeSeconds = [single]($timeMinutes * [single]60)
            $points.Add([pscustomobject]@{ rt = [double]$timeSeconds; intensity = [double]$intensity })
        }

        if ($points.Count -gt 0) {
            $blocks.Add([pscustomobject]@{
                index = $blocks.Count
                id = $id
                declared_points = $declaredPoints
                points = @($points)
            })
        }
    }
    return @($blocks)
}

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
    $packageCli = Join-Path $packageRoot 'bin\streamfind.exe'
    $serviceStatus = (& $packageCli service status 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0 -or $serviceStatus -notmatch [regex]::Escape("Endpoint: $ServiceEndpoint")) {
        throw "The packaged service is not running at $ServiceEndpoint. Status: $serviceStatus"
    }
} else {
    $executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
}
$runId = [Guid]::NewGuid().ToString('N')
$database = Join-Path $repoRoot "tmp\projects\streamfind-cpp-$($Vendor.ToLowerInvariant())-reader-$runId.sf"
$projectId = "reader-cpp-$($Vendor.ToLowerInvariant())"
New-Item -ItemType Directory -Force -Path (Split-Path $database -Parent) | Out-Null
Remove-Item -Force -Recurse -ErrorAction SilentlyContinue $database
$env:STREAMFIND_CATALOGUE = $catalogue
if ($Packaged) {
    $env:STREAMFIND_SERVICE_ENDPOINT = $ServiceEndpoint
    $env:PATH = (Join-Path $packageRoot 'bin') + ';' + $env:PATH
} else {
    $env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH
}

$process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
$script:requestId = 8
try {
    Initialize-Mcp $process | Out-Null
    Invoke-McpTool $process 2 'create' @{
        project_path = $database
        plugin = 'mass_spec'
    } | Out-Null
    $workflow = @{
        metadata = @{
            name = 'Test vendor readers'
            description = 'Run the streamfind development workflow for test vendor readers.'
            schema_version = 3
            workflow_id = 'test-vendor-readers'
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{
                id = 1
                operation = 'mass_spec.base.read_mass_spec_files'
                parameters = @{ source_paths = @($InputPath) }
                inputs = @{}
                position = @{}
            },
            @{
                id = 2
                operation = 'mass_spec.base.get_spectra_headers'
                parameters = $spectrumHeaderParameters
                inputs = @{}
                position = @{}
            },
            @{
                id = 3
                operation = 'mass_spec.base.get_raw_spectra'
                parameters = $rawSpectrumParameters
                inputs = @{}
                position = @{}
            },
            @{
                id = 4
                operation = 'mass_spec.chromatograms.get_chromatograms_headers'
                parameters = @{ analysis_names = $selectedAnalysisNames; indices = @() }
                inputs = @{}
                position = @{}
            },
            @{
                id = 5
                operation = 'mass_spec.base.get_raw_chromatograms'
                parameters = @{ analysis_names = $selectedAnalysisNames; indices = @() }
                inputs = @{}
                position = @{}
            }
        )
        connections = @(
            @{
                source_operation = 1
                source_port = 'analyses_result'
                target_operation = 2
                target_port = 'analyses_result'
            },
            @{
                source_operation = 1
                source_port = 'spectra_headers_result'
                target_operation = 2
                target_port = 'spectra_headers_result'
            },
            @{
                source_operation = 1
                source_port = 'analyses_result'
                target_operation = 3
                target_port = 'analyses_result'
            },
            @{
                source_operation = 2
                source_port = 'spectra_headers_result'
                target_operation = 3
                target_port = 'spectra_headers_result'
            },
            @{
                source_operation = 1
                source_port = 'analyses_result'
                target_operation = 4
                target_port = 'analyses_result'
            },
            @{
                source_operation = 1
                source_port = 'chromatograms_headers_result'
                target_operation = 4
                target_port = 'chromatograms_headers_result'
            },
            @{
                source_operation = 1
                source_port = 'analyses_result'
                target_operation = 5
                target_port = 'analyses_result'
            },
            @{
                source_operation = 4
                source_port = 'chromatograms_headers_result'
                target_operation = 5
                target_port = 'chromatograms_headers_result'
            }
        )
    }
    $workflowRevision = (Invoke-McpTool $process 3 'get_workflow' @{ project_path = $database }).metadata.definition_revision
    $workflow.metadata.definition_revision = [int]$workflowRevision
    Invoke-McpTool $process 4 'set_workflow' @{
        project_path = $database
        workflow = $workflow
    } | Out-Null
    $validation = Invoke-McpTool $process 5 'validate_workflow' @{
        project_path = $database
        workflow = $workflow
    }
    if (-not $validation.valid) {
        throw "Thermo workflow validation failed: $($validation | ConvertTo-Json -Compress -Depth 8)"
    }
    $execution = Invoke-McpTool $process 6 'run_workflow' @{ project_path = $database }
    if ($null -eq $execution) {
        throw "Expected a completed $Vendor reader workflow execution"
    }
    Wait-ReaderWorkflow $process $database
    $inventory = @(Invoke-McpTool $process 7 'get_result_inventory' @{ project_path = $database })
    $requiredOutputs = @(
        @{ producer = '1'; port = 'analyses_result'; label = 'summary' },
        @{ producer = '1'; port = 'spectra_headers_result'; label = 'reader spectrum headers' },
        @{ producer = '1'; port = 'chromatograms_headers_result'; label = 'reader chromatogram headers' },
        @{ producer = '2'; port = 'spectra_headers_result'; label = 'selected spectrum headers' },
        @{ producer = '3'; port = 'spectra_result'; label = 'spectrum points' },
        @{ producer = '4'; port = 'chromatograms_headers_result'; label = 'selected chromatogram headers' },
        @{ producer = '5'; port = 'chromatograms_result'; label = 'chromatogram points' }
    )
    foreach ($required in $requiredOutputs) {
        $published = @($inventory | Where-Object {
                [string]$_.producer_instance -eq $required.producer -and
                [string]$_.contract_id -eq $required.port -and
                [string]$_.status -eq 'published'
            })
        if ($published.Count -ne 1) {
            throw "Expected one published $($required.label) result; found $($published.Count). Inventory=$($inventory | ConvertTo-Json -Depth 6 -Compress)"
        }
    }

    Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
    $script:requestId++
    $reopenedInventory = @(Invoke-McpTool $process $script:requestId 'get_result_inventory' @{ project_path = $database })
    $script:requestId++
    foreach ($required in $requiredOutputs) {
        $published = @($reopenedInventory | Where-Object {
                [string]$_.producer_instance -eq $required.producer -and
                [string]$_.contract_id -eq $required.port -and
                [string]$_.status -eq 'published'
            })
        if ($published.Count -ne 1) {
            throw "Project reopen lost the published $($required.label) result. Inventory=$($reopenedInventory | ConvertTo-Json -Depth 6 -Compress)"
        }
    }
    $inventory = $reopenedInventory
    Write-Host '  Project closed and reopened; all published reader outputs are available.'

    $summary = Get-PublishedResultData $process $database $inventory '1' 'analyses_result' @(
        'analysis', 'file_name', 'file_path', 'file_dir', 'file_extension', 'format',
        'number_spectra', 'number_chromatograms', 'start_rt', 'end_rt', 'min_mz', 'max_mz',
        'has_ion_mobility', 'time_stamp', 'type'
    ) 10000
    if ($Vendor -eq 'AgilentChemstation') {
        $directoryName = [IO.Path]::GetFileNameWithoutExtension($InputPath)
        $sourceStreams = @(Get-ChildItem -LiteralPath $InputPath -File | Where-Object { $_.Name -match '^(?i:MSD\d+|DATA)\.MS$' })
        if ($sourceStreams.Count -eq 0) {
            $expectedCatalogNames = @("${directoryName}_UV")
        } else {
            $expectedCatalogNames = @($sourceStreams | ForEach-Object {
                    $ordinal = 1000000
                    if ($_.BaseName -match '^MSD(?<number>\d+)$') { $ordinal = [int]$Matches.number }
                    [pscustomobject]@{ ordinal = $ordinal; analysis = "${directoryName}_$($_.BaseName)" }
                } | Sort-Object ordinal | ForEach-Object { $_.analysis })
        }
        $actualCatalogNames = @($summary.data | ForEach-Object { [string]$_.analysis })
        $actualCatalogNamesSorted = @($actualCatalogNames | Sort-Object)
        $expectedCatalogNamesSorted = @($expectedCatalogNames | Sort-Object)
        if (($actualCatalogNamesSorted -join "`n") -cne ($expectedCatalogNamesSorted -join "`n")) {
            throw "Agilent ChemStation analysis catalog did not expose exactly the source streams. Expected=$($expectedCatalogNames -join ', '); actual=$($actualCatalogNames -join ', ')."
        }
    }
    $matchingSummaries = @($summary.data)
    if ($selectedAnalysisNames.Count -gt 0) {
        $matchingSummaries = @($summary.data | Where-Object {
                $analysisName = [string]$_.analysis
                foreach ($pattern in $selectedAnalysisNames) {
                    if ($analysisName -match $pattern) { return $true }
                }
                return $false
            })
    }
    if ($matchingSummaries.Count -ne 1) {
        throw "$Vendor reader expected one summary row for the selected analysis but found $($matchingSummaries.Count)."
    }
    $summaryRow = $matchingSummaries[0]
    if (-not [string]::IsNullOrWhiteSpace($ExpectedAnalysisName) -and
        [string]$summaryRow.analysis -cne $ExpectedAnalysisName) {
        throw "Reader analysis name '$($summaryRow.analysis)' does not match expected embedded-name result '$ExpectedAnalysisName'."
    }
    if ($ExpectChromatogramOnly) {
        if ([int64]$summaryRow.number_spectra -ne 0 -or
            [int64]$summaryRow.number_chromatograms -le 0 -or
            [string]$summaryRow.type -notin @('chromatogram', 'UV')) {
            throw "$Vendor reader did not preserve chromatogram-only or UV-only type and counts in the analysis summary."
        }
    } elseif ([int64]$summaryRow.number_spectra -le 0 -or
        [string]$summaryRow.type -notin @('MS', 'UV')) {
        throw "$Vendor reader summary did not report a populated acquisition with a supported reader type."
    }
    if ([string]$summaryRow.file_path -ne $InputPath -or
        [string]$summaryRow.file_name -ne (Split-Path $InputPath -Leaf) -or
        [string]$summaryRow.file_dir -ne (Split-Path $InputPath -Parent) -or
        [string]$summaryRow.file_extension -ne [IO.Path]::GetExtension($InputPath).ToLowerInvariant()) {
        throw "$Vendor analysis identity fields are incomplete or inconsistent with its source path: $($summaryRow | ConvertTo-Json -Compress)."
    }
    if ($Vendor -in @('AgilentMassHunter', 'AgilentQtof', 'AgilentIms')) {
        if ([string]$summaryRow.format -ne 'AgilentMassHunterD') {
            throw "Agilent MassHunter summary format is incorrect: $($summaryRow | ConvertTo-Json -Compress)."
        }
    }
    if ($Vendor -eq 'AgilentIms' -and -not [bool]$summaryRow.has_ion_mobility) {
        throw 'Agilent IMS summary did not report ion mobility.'
    }
    if ($Vendor -eq 'AgilentIms' -and
        [IO.Path]::GetFileNameWithoutExtension($InputPath) -ieq 'mix1' -and
        [int64]$summaryRow.number_spectra -ne 760028) {
        throw "Agilent IMS summary did not report all 760,028 raw scans: $($summaryRow | ConvertTo-Json -Compress)."
    }
    if ($Vendor -eq 'AgilentChemstation' -and -not $ExpectChromatogramOnly -and
        [string]::IsNullOrWhiteSpace([string]$summaryRow.time_stamp)) {
        throw 'Agilent ChemStation acquisition date was not preserved in the public analysis summary.'
    }
    if (-not [string]::IsNullOrWhiteSpace($ExpectedTimestamp) -and
        [string]$summaryRow.time_stamp -cne $ExpectedTimestamp) {
        throw "Reader timestamp '$($summaryRow.time_stamp)' does not match the expected source timestamp '$ExpectedTimestamp'."
    }
    $selectedSpectrumHeaderRows = [System.Collections.Generic.List[object]]::new()
    $spectrumHeaderOffset = 0
    do {
        $spectrumHeaderPage = Get-PublishedResultData $process $database $inventory '2' 'spectra_headers_result' @(
            'analysis', 'index', 'scan', 'array_length', 'polarity', 'level', 'mode', 'lowmz', 'highmz', 'rt', 'mobility', 'tic', 'bpmz', 'bpint',
            'precursor_mz', 'precursor_intensity', 'window_mz', 'window_mzlow', 'window_mzhigh', 'activation_ce'
        ) 10000 @() $spectrumHeaderOffset
        foreach ($header in @($spectrumHeaderPage.data)) { $selectedSpectrumHeaderRows.Add($header) }
        $spectrumHeaderOffset += [int]$spectrumHeaderPage.returned_rows
        if ([int]$spectrumHeaderPage.returned_rows -eq 0 -and $spectrumHeaderPage.has_more) {
            throw 'Selected spectrum header export returned an empty intermediate page.'
        }
    } while ($spectrumHeaderPage.has_more)
    $spectrumPoints = Get-PublishedResultData $process $database $inventory '3' 'spectra_result' @(
        'rt', 'mz', 'intensity'
    ) 1
    $selectedSpectrumHeaders = @($selectedSpectrumHeaderRows)
    $expectedSpectrumPointCount = [int64]0
    $unknownSelectedArrayLength = 0
    $selectedArrayHeaderCount = 0
    foreach ($header in $selectedSpectrumHeaders) {
        if ($rawSpectrumParameters.ContainsKey('indices') -and $rawSpectrumParameters.indices.Count -gt 0 -and
            $rawSpectrumParameters.indices -notcontains [int]$header.index) {
            continue
        }
        $selectedArrayHeaderCount++
        if ($null -eq $header.array_length) {
            $unknownSelectedArrayLength++
            continue
        }
        if ([int64]$header.array_length -lt 0) {
            throw "$Vendor reader reported an invalid negative point count for selected spectrum index $($header.index)."
        }
        $expectedSpectrumPointCount += [int64]$header.array_length
    }
    if (-not $ExpectChromatogramOnly -and ($selectedSpectrumHeaders.Count -eq 0 -or
        ($unknownSelectedArrayLength -eq 0 -and [int64]$spectrumPoints.row_count -ne $expectedSpectrumPointCount) -or
        ($unknownSelectedArrayLength -gt 0 -and
            ($unknownSelectedArrayLength -ne 1 -or $selectedArrayHeaderCount -ne 1 -or
                [int64]$spectrumPoints.row_count -le $expectedSpectrumPointCount)))) {
        throw "$Vendor reader did not publish spectrum headers and point data (headers=$($selectedSpectrumHeaders.Count), points=$([int64]$spectrumPoints.row_count), expectedPoints=$expectedSpectrumPointCount)."
    }
    if ($Vendor -eq 'AgilentIms' -and
        [IO.Path]::GetFileNameWithoutExtension($InputPath) -ieq 'mix1') {
        $expectedImsIndices = @($spectrumHeaderParameters.indices | Sort-Object -Unique)
        $actualImsIndices = @($selectedSpectrumHeaders | ForEach-Object { [int]$_.index } | Sort-Object -Unique)
        if (($expectedImsIndices -join ',') -cne ($actualImsIndices -join ',')) {
            throw "Agilent IMS selected header indices differ from the request. Expected=$($expectedImsIndices -join ','); actual=$($actualImsIndices -join ',')."
        }
        $firstHeader = $selectedSpectrumHeaders | Where-Object { [int]$_.index -eq 0 } | Select-Object -First 1
        $middleHeader = $selectedSpectrumHeaders | Where-Object { [int]$_.index -eq 379990 } | Select-Object -First 1
        $lastHeader = $selectedSpectrumHeaders | Where-Object { [int]$_.index -eq 760026 } | Select-Object -First 1
        if (($null -ne $firstHeader -and
                ([int]$firstHeader.array_length -ne 165376 -or
                    [int]$firstHeader.level -ne 2 -or [int]$firstHeader.polarity -ne 1 -or
                    [math]::Abs([double]$firstHeader.rt - 4.339) -gt 0.001 -or
                    [math]::Abs([double]$firstHeader.mobility) -gt 0.001 -or
                    [math]::Abs([double]$firstHeader.activation_ce - 20.0) -gt 0.001 -or
                    [double]$firstHeader.lowmz -le 0 -or [double]$firstHeader.highmz -le [double]$firstHeader.lowmz -or
                    $null -ne $firstHeader.precursor_mz -or $null -ne $firstHeader.window_mz -or
                    $null -ne $firstHeader.window_mzlow -or $null -ne $firstHeader.window_mzhigh)) -or
            ($null -ne $middleHeader -and
                ([int]$middleHeader.level -ne 2 -or [int]$middleHeader.scan -ne 379991 -or
                    [math]::Abs([double]$middleHeader.rt - 991.086) -gt 0.001 -or
                    [math]::Abs([double]$middleHeader.mobility - 57.233808) -gt 0.001 -or
                    [math]::Abs([double]$middleHeader.activation_ce - 20.0) -gt 0.001)) -or
            ($null -ne $lastHeader -and
                ([int]$lastHeader.level -ne 1 -or [int]$lastHeader.scan -ne 760027 -or
                    [math]::Abs([double]$lastHeader.rt - 1979.119) -gt 0.001 -or
                    [math]::Abs([double]$lastHeader.mobility - 59.868) -gt 0.001 -or
                    $null -ne $lastHeader.activation_ce))) {
            throw "Agilent IMS public headers did not preserve frame levels, calibrated mass bounds, mobility, collision energy, and missing precursor values: $($selectedSpectrumHeaders | ConvertTo-Json -Compress)."
        }
    }

    $chromatogramHeaders = Get-PublishedResultData $process $database $inventory '4' 'chromatograms_headers_result' @(
        'analysis', 'index', 'chromatogram_id', 'array_length', 'polarity', 'precursor_mz', 'activation_ce',
        'product_mz', 'signal_type', 'chromatogram_type', 'detector', 'channel', 'units', 'wavelength_nm',
        'interval_ms', 'intensity_multiplier', 'start_time', 'end_time'
    )
    $chromatogramPoints = Get-PublishedResultData $process $database $inventory '5' 'chromatograms_result' @(
        'index', 'rt', 'raw_intensity'
    ) 1
    $headers = @($chromatogramHeaders.data)
    if (($headers.Count -eq 0 -or [int64]$chromatogramPoints.row_count -le 0) -and -not $AllowNoChromatograms) {
        throw "$Vendor reader did not publish chromatogram headers and point data. Header result=$($chromatogramHeaders | ConvertTo-Json -Depth 6 -Compress) Point result=$($chromatogramPoints | ConvertTo-Json -Depth 6 -Compress)"
    }
    if ([int64]$summaryRow.number_chromatograms -ne $headers.Count) {
        throw "$Vendor summary reports $($summaryRow.number_chromatograms) chromatograms but $($headers.Count) headers were published."
    }
    if ($AllowNoChromatograms -and $headers.Count -eq 0 -and [int64]$chromatogramPoints.row_count -ne 0) {
        throw "$Vendor reader published $($chromatogramPoints.row_count) chromatogram points without any headers."
    }
    $expectedPointCount = [int64]0
    foreach ($header in $headers) {
        if ([int64]$header.array_length -lt 0) {
            throw "$Vendor reader reported an unknown point count for chromatogram index $($header.index)."
        }
        $expectedPointCount += [int64]$header.array_length
    }
    if ($expectedPointCount -ne [int64]$chromatogramPoints.row_count) {
        throw "Chromatogram headers declare $expectedPointCount points but the reader published $($chromatogramPoints.row_count)."
    }
    $pointRowsByIndex = @{}
    if ($VerifyTxtSourcePoints -or -not [string]::IsNullOrWhiteSpace($ExportChromatogramsPath)) {
        $pointOffset = 0
        do {
            $pointPage = Get-PublishedResultData $process $database $inventory '5' 'chromatograms_result' @(
                'index', 'rt', 'raw_intensity'
            ) 10000 @() $pointOffset
            foreach ($point in @($pointPage.data)) {
                $key = [string][int]$point.index
                if (-not $pointRowsByIndex.ContainsKey($key)) { $pointRowsByIndex[$key] = [System.Collections.Generic.List[object]]::new() }
                $pointRowsByIndex[$key].Add($point)
            }
            $pointOffset += [int]$pointPage.returned_rows
            if ([int]$pointPage.returned_rows -eq 0 -and $pointPage.has_more) {
                throw 'Chromatogram point verification returned an empty intermediate page.'
            }
        } while ($pointPage.has_more)
    }
    if ($VerifyTxtSourcePoints) {
        if ($Vendor -ne 'Shimadzu' -or [IO.Path]::GetExtension($InputPath) -ine '.txt') {
            throw '-VerifyTxtSourcePoints requires a Shimadzu TXT input.'
        }
        $sourceBlocks = @(Read-ShimadzuTxtChromatograms -Path $InputPath)
        if ($sourceBlocks.Count -ne $headers.Count) {
            throw "TXT source has $($sourceBlocks.Count) parsed chromatogram blocks but the public reader returned $($headers.Count) headers."
        }
        $maxTimeDelta = 0.0
        $maxIntensityDelta = 0.0
        $verifiedSourcePoints = 0
        for ($index = 0; $index -lt $sourceBlocks.Count; $index++) {
            $sourceBlock = $sourceBlocks[$index]
            $matchingHeader = @($headers | Where-Object { [int]$_.index -eq $index })
            if ($matchingHeader.Count -ne 1) { throw "Could not uniquely find public TXT chromatogram header index $index." }
            if ($sourceBlock.declared_points -ge 0 -and $sourceBlock.declared_points -ne $sourceBlock.points.Count) {
                throw "TXT source block '$($sourceBlock.id)' declares $($sourceBlock.declared_points) points but contains $($sourceBlock.points.Count)."
            }
            if ([int]$matchingHeader[0].array_length -ne $sourceBlock.points.Count) {
                throw "TXT chromatogram '$($sourceBlock.id)' has $($sourceBlock.points.Count) source points but the public header declares $($matchingHeader[0].array_length)."
            }
            $publicPoints = @($pointRowsByIndex[[string]$index])
            if ($publicPoints.Count -ne $sourceBlock.points.Count) {
                throw "TXT chromatogram '$($sourceBlock.id)' has $($sourceBlock.points.Count) source points but the public reader returned $($publicPoints.Count)."
            }
            for ($pointIndex = 0; $pointIndex -lt $sourceBlock.points.Count; $pointIndex++) {
                $expected = $sourceBlock.points[$pointIndex]
                $actual = $publicPoints[$pointIndex]
                $timeDelta = [Math]::Abs([double]$expected.rt - [double]$actual.rt)
                $intensityDelta = [Math]::Abs([double]$expected.intensity - [double]$actual.raw_intensity)
                $intensityTolerance = [Math]::Max(0.0001, [Math]::Abs([double]$expected.intensity) * 1e-7)
                if ($timeDelta -gt 0.0002 -or $intensityDelta -gt $intensityTolerance) {
                    throw "TXT chromatogram '$($sourceBlock.id)' differs from public-reader source values at point $pointIndex (time delta $timeDelta s; intensity delta $intensityDelta)."
                }
                if ($timeDelta -gt $maxTimeDelta) { $maxTimeDelta = $timeDelta }
                if ($intensityDelta -gt $maxIntensityDelta) { $maxIntensityDelta = $intensityDelta }
                $verifiedSourcePoints++
            }
        }
        Write-Host "  Compared all $verifiedSourcePoints TXT chromatogram points with source values (max time delta ${maxTimeDelta}s; max intensity delta $maxIntensityDelta)."
    }
    if (-not [string]::IsNullOrWhiteSpace($ExportChromatogramsPath)) {
        $exportPath = [IO.Path]::GetFullPath((Join-Path $repoRoot $ExportChromatogramsPath))
        $allowedRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'tmp\reader-parity')).TrimEnd('\') + '\'
        if (-not $exportPath.StartsWith($allowedRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Chromatogram exports must stay under tmp/reader-parity: $exportPath"
        }
        $exportParent = Split-Path -Parent $exportPath
        New-Item -ItemType Directory -Force -Path $exportParent | Out-Null
        $exportTraces = foreach ($header in $headers) {
            $tracePoints = @($pointRowsByIndex[[string][int]$header.index] | ForEach-Object {
                    [pscustomobject]@{ rt = [double]$_.rt; intensity = [double]$_.raw_intensity }
                })
            $wavelengthNm = $null
            if ($null -ne $header.wavelength_nm) {
                $candidateWavelength = [double]$header.wavelength_nm
                if ([double]::IsFinite($candidateWavelength)) { $wavelengthNm = $candidateWavelength }
            }
            [pscustomobject]@{
                analysis = [string]$header.analysis
                index = [int]$header.index
                id = [string]$header.chromatogram_id
                signal_type = [string]$header.signal_type
                chromatogram_type = [string]$header.chromatogram_type
                detector = [string]$header.detector
                channel = [string]$header.channel
                units = [string]$header.units
                array_length = [int]$header.array_length
                wavelength_nm = $wavelengthNm
                interval_ms = [double]$header.interval_ms
                start_time = [double]$header.start_time
                end_time = [double]$header.end_time
                points = $tracePoints
            }
        }
        $exportData = [pscustomobject]@{
            source_path = $InputPath
            analysis = [string]$summaryRow.analysis
            analysis_type = [string]$summaryRow.type
            chromatograms = @($exportTraces)
        }
        $json = ConvertTo-Json -InputObject $exportData -Depth 8 -Compress
        [IO.File]::WriteAllText($exportPath, $json, [System.Text.UTF8Encoding]::new($false))
        Write-Host "  Exported public chromatogram headers and points to $exportPath."
    }
    if (-not [string]::IsNullOrWhiteSpace($ExportSpectrumPath)) {
        if ($ExpectChromatogramOnly) { throw '-ExportSpectrumPath cannot be used with chromatogram-only input.' }
        $exportPath = [IO.Path]::GetFullPath((Join-Path $repoRoot $ExportSpectrumPath))
        $allowedRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'tmp\reader-parity')).TrimEnd('\') + '\'
        if (-not $exportPath.StartsWith($allowedRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Spectrum exports must stay under tmp/reader-parity: $exportPath"
        }
        $exportParent = Split-Path -Parent $exportPath
        New-Item -ItemType Directory -Force -Path $exportParent | Out-Null

        $allSpectrumHeaders = [System.Collections.Generic.List[object]]::new()
        # Keep the very large mix1 IMS export bounded; smaller IMS files can be fully crosswalked.
        $boundedImsHeaderExport = $Vendor -eq 'AgilentIms' -and [int64]$summaryRow.number_spectra -gt 100000
        if ($boundedImsHeaderExport) {
            foreach ($header in $selectedSpectrumHeaders) { $allSpectrumHeaders.Add($header) }
        } else {
            $headerOffset = 0
            do {
                $headerPage = Get-PublishedResultData $process $database $inventory '1' 'spectra_headers_result' @(
                    'analysis', 'index', 'scan', 'array_length', 'polarity', 'level', 'mode', 'lowmz', 'highmz', 'rt', 'mobility', 'tic', 'bpmz', 'bpint',
                    'precursor_mz', 'precursor_intensity', 'window_mz', 'window_mzlow', 'window_mzhigh', 'activation_ce'
                ) 10000 @() $headerOffset
                foreach ($header in @($headerPage.data)) { $allSpectrumHeaders.Add($header) }
                $headerOffset += [int]$headerPage.returned_rows
                if ([int]$headerPage.returned_rows -eq 0 -and $headerPage.has_more) {
                    throw 'Spectrum header export returned an empty intermediate page.'
                }
            } while ($headerPage.has_more)
        }

        $allSpectrumPoints = [System.Collections.Generic.List[object]]::new()
        $pointOffset = 0
        do {
            $pointPage = Get-PublishedResultData $process $database $inventory '3' 'spectra_result' @(
                'analysis', 'level', 'pre_mz', 'pre_mzlow', 'pre_mzhigh', 'pre_ce', 'rt', 'mz', 'intensity'
            ) 10000 @() $pointOffset
            foreach ($point in @($pointPage.data)) { $allSpectrumPoints.Add($point) }
            $pointOffset += [int]$pointPage.returned_rows
            if ([int]$pointPage.returned_rows -eq 0 -and $pointPage.has_more) {
                throw 'Spectrum point export returned an empty intermediate page.'
            }
        } while ($pointPage.has_more)

        if ($unknownSelectedArrayLength -eq 0 -and $allSpectrumPoints.Count -ne $expectedSpectrumPointCount) {
            throw "Spectrum export fetched $($allSpectrumPoints.Count) rows but selected headers declare $expectedSpectrumPointCount."
        }
        $pointArrays = [ordered]@{}
        $pointOffset = 0
        $headersWithArrays = @($selectedSpectrumHeaders | Where-Object {
                -not $rawSpectrumParameters.ContainsKey('indices') -or
                $rawSpectrumParameters.indices.Count -eq 0 -or
                $rawSpectrumParameters.indices -contains [int]$_.index
            })
        foreach ($header in ($headersWithArrays | Sort-Object { [int]$_.index })) {
            $pointCount = if ($null -eq $header.array_length) { -1 } else { [int]$header.array_length }
            if ($pointCount -lt 0) {
                if ($headersWithArrays.Count -ne 1) {
                    throw "Cannot split an unknown-length spectrum array when multiple spectra are selected; select index $($header.index) alone."
                }
                $pointCount = $allSpectrumPoints.Count
            }
            if ($pointCount -lt 0 -or $pointOffset + $pointCount -gt $allSpectrumPoints.Count) {
                throw "Cannot split selected spectrum point rows for index $($header.index)."
            }
            $points = [System.Collections.Generic.List[object]]::new()
            for ($pointIndex = 0; $pointIndex -lt $pointCount; $pointIndex++) {
                $row = $allSpectrumPoints[$pointOffset + $pointIndex]
                $points.Add([pscustomobject]@{
                    rt = [double]$row.rt
                    mz = [double]$row.mz
                    intensity = [double]$row.intensity
                })
            }
            $pointArrays[[string][int]$header.index] = @($points)
            $pointOffset += $pointCount
        }
        $publicSpectrumExport = [pscustomobject]@{
            source_path = $InputPath
            analysis = [string]$summaryRow.analysis
            summary = @($summaryRow)
            spectra_headers = @($allSpectrumHeaders)
            selected_spectrum_headers = $selectedSpectrumHeaders
            spectra_points = $pointArrays
        }
        $json = ConvertTo-Json -InputObject $publicSpectrumExport -Depth 8 -Compress
        [IO.File]::WriteAllText($exportPath, $json, [System.Text.UTF8Encoding]::new($false))
        Write-Host "  Exported public spectrum headers and selected arrays to $exportPath."
    }
    if ($Vendor -eq 'AgilentMassHunter') {
        $mrmHeaders = @($headers | Where-Object {
                [string]$_.signal_type -eq 'MS' -and [string]$_.chromatogram_type -in @('MRM', 'SRM')
            })
        if ($mrmHeaders.Count -eq 0) {
            throw 'Agilent MassHunter QQQ data did not publish any MRM chromatogram headers.'
        }
        if (@($mrmHeaders | Where-Object { [int]$_.polarity -ne $requestedPolarity }).Count -gt 0) {
            throw "Agilent MassHunter MRM polarity does not match the acquisition method ($requestedPolarity)."
        }

        $runFolder = Split-Path (Split-Path $InputPath -Parent) -Leaf
        $referenceDirectory = Get-ChildItem -LiteralPath (Join-Path $repoRoot 'tmp\reader-parity\agilent-qqq') -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name.StartsWith($runFolder, [StringComparison]::OrdinalIgnoreCase) } |
            Select-Object -First 1
        if ($null -ne $referenceDirectory) {
            $referencePath = Join-Path $referenceDirectory.FullName 'reference.json'
            if (Test-Path $referencePath -PathType Leaf) {
                $reference = Get-Content -LiteralPath $referencePath -Raw | ConvertFrom-Json
                $referenceTransitions = @($reference.chromatograms | Where-Object { [string]$_.type -in @('MRM', 'SRM') })
                if ($referenceTransitions.Count -ne $mrmHeaders.Count) {
                    throw "Native MRM header count $($mrmHeaders.Count) differs from mzML reference count $($referenceTransitions.Count)."
                }
                $srmFilter = @(@{ column = 'chromatogram_type'; operator = 'eq'; value = 'SRM' })
                $pointRows = [System.Collections.Generic.List[object]]::new()
                $offset = 0
                do {
                    $page = Get-PublishedResultData $process $database $inventory '5' 'chromatograms_result' @(
                        'index', 'precursor_mz', 'product_mz', 'rt', 'raw_intensity'
                    ) 10000 $srmFilter $offset
                    foreach ($point in @($page.data)) { $pointRows.Add($point) }
                    $offset += [int]$page.returned_rows
                } while ($page.has_more)

                foreach ($header in $mrmHeaders) {
                    $referenceMatches = @($referenceTransitions | Where-Object {
                            [Math]::Abs([double]$_.precursor_mz - [double]$header.precursor_mz) -le 0.01 -and
                            [Math]::Abs([double]$_.product_mz - [double]$header.product_mz) -le 0.01 -and
                            ($null -eq $_.collision_energy -or [Math]::Abs([double]$_.collision_energy - [double]$header.activation_ce) -le 0.1)
                        })
                    if ($referenceMatches.Count -ne 1) {
                        throw "Could not uniquely match native transition $($header.chromatogram_id) to the mzML reference."
                    }
                    $referenceTransition = $referenceMatches[0]
                    $nativeTransitionPoints = @($pointRows | Where-Object { [int]$_.index -eq [int]$header.index } | Sort-Object { [double]$_.rt })
                    $referenceTimes = @($referenceTransition.arrays | Where-Object { [string]$_.role -eq 'time' } | Select-Object -First 1)[0].values
                    $referenceIntensities = @($referenceTransition.arrays | Where-Object { [string]$_.role -eq 'intensity' } | Select-Object -First 1)[0].values
                    if ($nativeTransitionPoints.Count -ne $referenceTimes.Count -or $referenceTimes.Count -ne $referenceIntensities.Count) {
                        throw "Transition $($header.chromatogram_id) has $($nativeTransitionPoints.Count) native points versus $($referenceTimes.Count) mzML points."
                    }
                    for ($pointIndex = 0; $pointIndex -lt $nativeTransitionPoints.Count; $pointIndex++) {
                        $nativePoint = $nativeTransitionPoints[$pointIndex]
                        $timeDelta = [Math]::Abs([double]$nativePoint.rt - [double]$referenceTimes[$pointIndex])
                        $intensityDelta = [Math]::Abs([double]$nativePoint.raw_intensity - [double]$referenceIntensities[$pointIndex])
                        $intensityTolerance = [Math]::Max(0.02, [Math]::Abs([double]$referenceIntensities[$pointIndex]) * 1e-5)
                        if ($timeDelta -gt 0.002 -or $intensityDelta -gt $intensityTolerance) {
                            throw "Transition $($header.chromatogram_id) differs from mzML at point $pointIndex (time delta $timeDelta s; intensity delta $intensityDelta)."
                        }
                    }
                }
                Write-Host "  Compared all $($mrmHeaders.Count) MRM transition arrays with the corresponding mzML reference."
            }
        }
    }
    if ($Vendor -eq 'Shimadzu') {
        $micHeaders = @($headers | Where-Object { [string]$_.chromatogram_id -match '(?i)\bMIC\d*\b' })
        if ($RequireMic -and $micHeaders.Count -eq 0) {
            throw 'Shimadzu input did not publish the expected native MIC trace headers.'
        }
        if (@($micHeaders | Where-Object { [string]$_.chromatogram_type -ne 'MIC' }).Count -gt 0) {
            throw 'Shimadzu MIC chromatogram labels were not preserved in chromatogram_type.'
        }
    }
    Write-Host "C++ $Vendor reader workflow test passed: $InputPath (analysis=$($summaryRow.analysis); format=$($summaryRow.format); type=$($summaryRow.type); polarity $requestedPolarity; spectra=$($summaryRow.number_spectra), chromatograms=$($headers.Count), points=$expectedPointCount)"
} catch {
    Write-Host $_.ScriptStackTrace
    throw
} finally {
    try {
        if ($null -ne $process -and -not $process.HasExited -and (Test-Path $database)) {
            Invoke-McpTool $process $script:requestId 'close' @{ project_path = $database } | Out-Null
            $script:requestId++
        }
    } catch {
        Write-Warning "Could not close the reader test project cleanly: $($_.Exception.Message)"
    }
    Stop-StreamfindMcp $process
    Remove-Item -Force -Recurse -ErrorAction SilentlyContinue $database
    $env:STREAMFIND_CATALOGUE = $previousCatalogue
    $env:STREAMFIND_SERVICE_ENDPOINT = $previousEndpoint
    $env:PATH = $previousPath
}
