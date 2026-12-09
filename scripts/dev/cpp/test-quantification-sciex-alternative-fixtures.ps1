[CmdletBinding()]
param(
    [string]$Endpoint = 'http://127.0.0.1:8787',
    [switch]$Cleanup
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$databaseRoot = Join-Path $repoRoot 'tmp\projects'
New-Item -ItemType Directory -Force -Path $databaseRoot | Out-Null

$cases = @(
    [ordered]@{
        key = 'pac'
        source = 'E:\example_files\raw_vendor_files\sciex\201023_Pac.wiff'
        target_id = 'pac'
        target_name = 'Paclitaxel'
        quantifier_regex = '^SRM.*Q1=854\.233 Q3=569\.1.*$'
        qualifier_regex = '^SRM.*Q1=854\.233 Q3=285\.9.*$'
        quantifier_precursor = 854.232971
        quantifier_product = 569.099976
        qualifier_precursor = 854.232971
        qualifier_product = 285.899994
    },
    [ordered]@{
        key = 'if'
        source = 'E:\example_files\raw_vendor_files\sciex\201209_MM_2.wiff'
        target_id = 'if'
        target_name = 'Ifosfamide'
        quantifier_regex = '^SRM.*Q1=260\.958 Q3=153\.8.*$'
        qualifier_regex = '^SRM.*Q1=260\.958 Q3=92(?: |$).*'
        quantifier_precursor = 260.958008
        quantifier_product = 153.800003
        qualifier_precursor = 260.958008
        qualifier_product = 92.0
    }
)

function Invoke-Json {
    param([string]$Uri, [string]$Method = 'Get', [object]$Body)
    if ($null -eq $Body) { return Invoke-RestMethod -Uri $Uri -Method $Method }
    return Invoke-RestMethod -Uri $Uri -Method $Method -ContentType 'application/json' -Body ($Body | ConvertTo-Json -Depth 60)
}

function Get-LatestResult {
    param([string]$Session, [string]$Contract)
    $inventory = (Invoke-Json "$Endpoint/projects/$Session/results").results
    return $inventory | Where-Object { $_.contract_id -eq $Contract -and $_.status -eq 'published' } |
        Sort-Object created_at -Descending | Select-Object -First 1
}

function Get-Rows {
    param([string]$Session, [string]$Contract, [int]$Limit = 10000)
    $result = Get-LatestResult $Session $Contract
    if ($null -eq $result) { throw "No published $Contract result for $Session" }
    return (Invoke-Json "$Endpoint/projects/$Session/results/query" 'Post' @{
        result_id = $result.result_id
        mode = 'page'
        limit = $Limit
    }).rows
}

function Get-SampleAssignment {
    param([string]$Analysis)
    $trimmed = $Analysis.Trim()
    if ($trimmed -match '(?i)(?:BLW|Blank)') {
        return [ordered]@{ analysis = $Analysis; target_id = $script:TargetId; sample_type = 'blank'; exclude = $false; dilution_factor = 1.0 }
    }
    if ($trimmed -match '(?i)QC\s+([0-9]+(?:\.[0-9]+)?)') {
        return [ordered]@{ analysis = $Analysis; target_id = $script:TargetId; sample_type = 'qc'; nominal_concentration = [double]$Matches[1]; exclude = $false; dilution_factor = 1.0 }
    }
    if ($trimmed -match '_(\d+(?:\.\d+)?)(?: \(\d+\))?$') {
        $concentration = [double]$Matches[1]
        return [ordered]@{ analysis = $Analysis; target_id = $script:TargetId; sample_type = 'calibrator'; nominal_concentration = $concentration; calibration_level = $script:Levels[[string]$concentration]; exclude = $false; dilution_factor = 1.0 }
    }
    return [ordered]@{ analysis = $Analysis; target_id = $script:TargetId; sample_type = 'unknown'; exclude = $false; dilution_factor = 1.0 }
}

foreach ($case in $cases) {
    if (-not (Test-Path -LiteralPath $case.source -PathType Leaf)) { throw "Missing WIFF fixture: $($case.source)" }
    $session = "quantification-sciex-$($case.key)"
    $database = Join-Path $databaseRoot "$session.sf"
    $dataStore = Join-Path $database 'data'
    try { Invoke-Json "$Endpoint/projects/$session" 'Delete' | Out-Null } catch { }
    if (Test-Path -LiteralPath $database) { Remove-Item -LiteralPath $database -Recurse -Force }
    Invoke-Json "$Endpoint/projects" 'Post' @{ mode = 'create'; session_id = $session; project_path = $database } | Out-Null

    $readWorkflow = [ordered]@{
        metadata = @{
            name = 'Test quantification sciex alternative fixtures'
            description = 'Run the streamfind development workflow for test quantification sciex alternative fixtures.'
            schema_version = 3
            workflow_id = 'test-quantification-sciex-alternative-fixtures'
            version = 1
            definition_revision = 1
        }
        operations = @(@{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($case.source) }; inputs = @{}; position = @{} })
        connections = @()
    }
    $readWorkflow.metadata.definition_revision = [int](Invoke-Json "$Endpoint/projects/$session/workflow").workflow.metadata.definition_revision
    Invoke-Json "$Endpoint/projects/$session/workflow" 'Post' $readWorkflow | Out-Null
    Invoke-Json "$Endpoint/projects/$session/workflow/run" 'Post' @{ execution_mode = 'detailed' } | Out-Null
    do { Start-Sleep -Milliseconds 500; $state = Invoke-Json "$Endpoint/projects/$session/workflow/state" } while ($state.state -in @('queued', 'running', 'cancelling'))
    if ($state.state -ne 'completed') { throw "Reader workflow failed for ${session}: $($state | ConvertTo-Json -Depth 8 -Compress)" }

    $analysisRows = @(Get-Rows $session 'analyses_result')
    $analysisNames = @($analysisRows | ForEach-Object { [string]$_.analysis } | Where-Object { $_ } | Select-Object -Unique)
    $concentrations = @($analysisNames | ForEach-Object {
        if ($_ -match '_(\d+(?:\.\d+)?)(?: \(\d+\))?$') { [double]$Matches[1] }
    } | Sort-Object -Unique)
    $script:Levels = @{}
    $level = 1
    foreach ($concentration in $concentrations) { $script:Levels[[string]$concentration] = $level++ }
    $script:TargetId = $case.target_id
    $assignments = @($analysisNames | ForEach-Object { Get-SampleAssignment $_ })

    $method = [ordered]@{
        target_id = $case.target_id
        name = $case.target_name
        role = 'analyte'
        response_metric = 'area'
        normalization = 'none'
        regression_model = 'linear'
        weighting = 'none'
        intercept_mode = 'free'
        quantifier_chromatogram_type = 'SRM'
        quantifier_polarity = 1
        quantifier_precursor_mz = $case.quantifier_precursor
        quantifier_product_mz = $case.quantifier_product
        qualifier_chromatogram_type = 'SRM'
        qualifier_polarity = 1
        qualifier_precursor_mz = $case.qualifier_precursor
        qualifier_product_mz = $case.qualifier_product
        enabled = $true
    }

    $calibrationAssignments = @($assignments | Where-Object sample_type -eq 'calibrator')
    $quantificationAssignments = @($assignments | Where-Object sample_type -ne 'calibrator')
    foreach ($row in $calibrationAssignments) { [void]$row.Remove('sample_type'); [void]$row.Remove('exclude'); $row.concentration_unit = 'µg/L' }
    foreach ($row in $quantificationAssignments) { [void]$row.Remove('exclude'); $row.concentration_unit = 'µg/L' }
    $workflow = [ordered]@{
        metadata = [ordered]@{
            schema_version = 3
            workflow_id = 'test-quantification-sciex-alternative-fixtures'
            version = 1
            definition_revision = 1
            name = "SCIEX $($case.target_name) quantification diagnostic"
            description = 'Alternative no-internal-standard diagnostic using the same peak-finding settings as the NDMA workflow.'
        }
        operations = @(
            @{ id = 1; operation = 'mass_spec.base.read_mass_spec_files'; parameters = @{ source_paths = @($case.source) }; inputs = @{}; position = @{ x = 700; y = 650 } },
            @{ id = 2; operation = 'mass_spec.chromatograms.load_chromatograms'; parameters = @{ analysis_names = @(); chromatogram_id_regex = @($case.quantifier_regex, $case.qualifier_regex); invert = $false; ignore_case = $false }; inputs = @{}; position = @{ x = 1150; y = 550 } },
            @{ id = 3; operation = 'mass_spec.chromatograms.find_chromatogram_peaks'; parameters = @{ analysis_names = @(); indices = @(); merge = $true; merge_distance = 5; min_peak_height = 0; min_snr = 5; peak_trace_padding_seconds = 5 }; inputs = @{}; position = @{ x = 1550; y = 650 } },
            @{ id = 5; operation = 'mass_spec.chromatograms.mrm_calibration'; parameters = @{ mrm_quantification_method = @($method); mrm_calibration_analyses_assignments = $calibrationAssignments; minimum_calibration_points = 3; require_qualifier = $false }; inputs = @{}; position = @{ x = 1950; y = 850 } },
            @{ id = 6; operation = 'mass_spec.chromatograms.mrm_quantification'; parameters = @{ mrm_quantification_analyses_assignments = $quantificationAssignments; require_qualifier = $false; qc_max_relative_error = 20 }; inputs = @{}; position = @{ x = 2250; y = 850 } }
        )
        connections = @(
            @{ source_operation = 1; source_port = 'analyses_result'; target_operation = 2; target_port = 'analyses_result' },
            @{ source_operation = 1; source_port = 'chromatograms_headers_result'; target_operation = 2; target_port = 'chromatograms_headers_result' },
            @{ source_operation = 2; source_port = 'chromatograms_result'; target_operation = 3; target_port = 'chromatograms_result' },
            @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = 5; target_port = 'chromatogram_peaks_result' },
            @{ source_operation = 3; source_port = 'chromatogram_peaks_result'; target_operation = 6; target_port = 'chromatogram_peaks_result' },
            @{ source_operation = 5; source_port = 'mrm_quantification_method_result'; target_operation = 6; target_port = 'mrm_quantification_method_result' },
            @{ source_operation = 5; source_port = 'mrm_calibration_observations_result'; target_operation = 6; target_port = 'mrm_calibration_observations_result' },
            @{ source_operation = 5; source_port = 'mrm_calibration_models_result'; target_operation = 6; target_port = 'mrm_calibration_models_result' }
        )
    }
    $workflow.metadata.definition_revision = [int](Invoke-Json "$Endpoint/projects/$session/workflow").workflow.metadata.definition_revision
    $validation = Invoke-Json "$Endpoint/projects/$session/workflow/validate" 'Post' @{ workflow = $workflow }
    if (-not $validation.valid) { throw "Validation failed for ${session}: $($validation | ConvertTo-Json -Depth 10 -Compress)" }
    Invoke-Json "$Endpoint/projects/$session/workflow" 'Post' $workflow | Out-Null
    $exportPath = Join-Path $databaseRoot "$session.workflow.json"
    $workflow | ConvertTo-Json -Depth 60 | Set-Content -LiteralPath $exportPath -Encoding utf8
    Invoke-Json "$Endpoint/projects/$session/workflow/run" 'Post' @{ execution_mode = 'detailed' } | Out-Null
    Write-Output "Started $session with $($analysisNames.Count) analyses and $($assignments.Count) assignment rows"
}

$pending = @($cases | ForEach-Object { "quantification-sciex-$($_.key)" })
do {
    Start-Sleep -Seconds 2
    foreach ($session in @($pending)) {
        $state = Invoke-Json "$Endpoint/projects/$session/workflow/state"
        if ($state.state -notin @('queued', 'running', 'cancelling')) {
            Write-Output "$session state=$($state.state)"
            if ($state.state -ne 'completed') { throw "Workflow failed for ${session}: $($state | ConvertTo-Json -Depth 8 -Compress)" }
            $pending = @($pending | Where-Object { $_ -ne $session })
        }
    }
} while ($pending.Count -gt 0)

foreach ($case in $cases) {
    $session = "quantification-sciex-$($case.key)"
    $model = @(Get-Rows $session 'mrm_calibration_models_result' 5)[0]
    $points = @(Get-Rows $session 'mrm_calibration_observations_result' 5)
    $quantification = @(Get-Rows $session 'mrm_quantification_result' 6)
    $results = @($quantification | Where-Object { $_.role -eq 'analyte' })
    Write-Output "--- $session"
    $model | Select-Object target_id,fit_status,n_points,coefficient_0,coefficient_1,r_squared,range_min,range_max | ConvertTo-Json -Depth 4
    Write-Output ("points={0}; included={1}; excluded={2}; results={3}" -f $points.Count, @($points | Where-Object included).Count, @($points | Where-Object { -not $_.included }).Count, $results.Count)
    $results | Group-Object status | Select-Object Name,Count | ConvertTo-Json -Depth 4
    if ($Cleanup) {
        try { Invoke-Json "$Endpoint/projects/$session" 'Delete' | Out-Null } catch { }
        $database = Join-Path $databaseRoot "$session.sf"
        $dataStore = Join-Path $database 'data'
        Remove-Item -LiteralPath $database -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath ([IO.Path]::ChangeExtension($database, '.workflow.json')) -Force -ErrorAction SilentlyContinue
    }
}
