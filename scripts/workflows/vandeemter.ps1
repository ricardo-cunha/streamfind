[CmdletBinding()]
param(
    [string]$ProjectName = 'dev-vandeemter',
    [string]$ServiceEndpoint = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repoRoot 'scripts/workflows/_lib/workflow-project-common.ps1')
$dataRoot = Get-StreamfindDataRoot -RepositoryRoot $repoRoot
$flows = @(2.0, 4.0, 6.0, 8.0, 10.0, 15.0, 20.0)
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
$control = [Collections.Generic.List[object]]::new()
$nodeOffset = 0

function Add-WorkflowNode($operation, $parameters = @{}, $x = 0, $y = 0) {
    $id = $ops.Count + 1 + $nodeOffset
    $ops.Add(@{ id = $id; operation = $operation; parameters = $parameters
        position = @{ x = $x; y = $y }; parameters_expanded = $false })
    return $id
}
function Connect-WorkflowNode($source, $port, $target, $inputPort) {
    $edges.Add(@{ source_operation = $source; source_port = $port
        target_operation = $target; target_port = $inputPort })
}
function Connect-WorkflowNext($source, $target) {
    $control.Add(@{ source_operation = $source; source_port = 'next'
        target_operation = $target; target_port = 'execution' })
}
function Add-Arithmetic($mode, $left, $leftPort, $right, $rightPort, $x, $y, $label) {
    $node = Add-WorkflowNode 'streamfind.operators.real_arithmetic' @{ mode = $mode; pref_label = $label } $x $y
    Connect-WorkflowNode $left $leftPort $node 'left'
    Connect-WorkflowNode $right $rightPort $node 'right'
    return $node
}

# Define the file mapping explicitly. Folder 10 uses a different sample prefix.
$pathsByTrace = @{}
foreach ($role in @('sample', 'blank')) {
    foreach ($replicate in 1..3) {
        $paths = @()
        foreach ($flow in $flows) {
            $group = [string][int]$flow
            $prefix = if ($role -eq 'sample' -and $group -eq '10') { '10Sample' }
                elseif ($role -eq 'sample') { "${group}SAMPLE" } else { "${group}BLANK" }
            $relative = "generic/vandeemter/$group/${prefix}_$replicate.CSV"
            $paths += (Resolve-Path -LiteralPath (Join-Path $dataRoot $relative)).Path
        }
        $pathsByTrace["$role-$replicate"] = $paths
    }
}

# The loop body owns the six traces for one flow condition.
$flowInput = Add-WorkflowNode 'streamfind.inputs.real_array_value' @{
    value = $flows; pref_label = 'Flow rates'; definition = 'Volumetric flow rate in µL/min.'
} 0 0
$flowSet = Add-WorkflowNode 'streamfind.variables.set_real_array' @{ name = 'flow_rates' } 380 0
Connect-WorkflowNode $flowInput 'values' $flowSet 'values'
$previous = $flowSet
foreach ($setting in @(
    @{ name = 'column_length_mm'; value = 3.0; label = 'Column length (mm)' },
    @{ name = 'column_diameter_mm'; value = 0.35; label = 'Column internal diameter (mm)' },
    @{ name = 'half_height'; value = 0.5; label = 'Half prominence fraction' },
    @{ name = 'plate_factor'; value = 5.54; label = 'Half-height plate factor' },
    @{ name = 'four'; value = 4.0; label = 'Four' },
    @{ name = 'three'; value = 3.0; label = 'Three' },
    @{ name = 'pi'; value = [Math]::PI; label = 'Pi' }
)) {
    $position = $ops.Count * 380
    $valueNode = Add-WorkflowNode 'streamfind.inputs.real_value' @{ value = $setting.value; pref_label = $setting.label } $position 0
    $set = Add-WorkflowNode 'streamfind.variables.set_real' @{ name = $setting.name; pref_label = $setting.label } ($position + 350) 0
    Connect-WorkflowNode $valueNode 'value' $set 'value'
    Connect-WorkflowNext $previous $set
    $previous = $set
}
$empty = Add-WorkflowNode 'streamfind.inputs.real_array_value' @{ value = @(); pref_label = 'Empty series' } 0 450
foreach ($name in @('velocities', 'heights')) {
    $set = Add-WorkflowNode 'streamfind.variables.set_real_array' @{ name = $name } ($ops.Count * 380) 450
    Connect-WorkflowNode $empty 'values' $set 'values'
    Connect-WorkflowNext $previous $set
    $previous = $set
}
$flowGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'flow_rates'; pref_label = 'Flow rates' } ($ops.Count * 380) 0
Connect-WorkflowNext $previous $flowGet
$loopId = $ops.Count + 1
$loopPosition = @{ x = ($ops.Count * 380); y = 0 }

$rootOps = $ops; $rootEdges = $edges; $rootControl = $control
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
$control = [Collections.Generic.List[object]]::new()
$itemTargets = @()
$pairs = @()
foreach ($role in @('sample', 'blank')) {
    foreach ($replicate in 1..3) {
        $row = $pairs.Count * 550
        $lookup = Add-WorkflowNode 'streamfind.array_operations.lookup_real_string' @{
            keys = $flows; values = $pathsByTrace["$role-$replicate"]; pref_label = "$role $replicate path"
        } 0 $row
        $itemTargets += @{ operation_id = $lookup; target_port = 'parameter:key' }
        $read = Add-WorkflowNode 'streamfind.inputs.read_csv' @{
            header = $false; delimiter = "`t"; encoding = 'utf-16'
            column_names = @('x', 'y'); column_types = @('real', 'real')
            pref_label = "$role $replicate"
        } 380 $row
        Connect-WorkflowNode $lookup 'value' $read 'parameter:csv_input_path'
        $xy = Add-WorkflowNode 'streamfind.converters.table_xy_to_arrays' @{
            x_column = 'x'; y_column = 'y'; null_policy = 'drop_pair'
            x_values_pref_label = 'Time (min)'; y_values_pref_label = 'Signal'
            x_values_definition = 'First CSV column, time in minutes.'
            y_values_definition = 'Second CSV column, detector signal.'
        } 760 $row
        Connect-WorkflowNode $read 'table' $xy 'table'
        $pair = Add-WorkflowNode 'streamfind.array_operations.prepare_pair' @{} 1140 $row
        Connect-WorkflowNode $xy 'x_values' $pair 'x'
        Connect-WorkflowNode $xy 'y_values' $pair 'y'
        $pairs += $pair
    }
}
$grid = Add-WorkflowNode 'streamfind.array_operations.common_grid' @{ pref_label = 'Common time (min)' } 1520 1200
foreach ($pair in $pairs) { Connect-WorkflowNode $pair 'x' $grid 'coordinates' }
$aligned = @()
foreach ($pair in $pairs) {
    $node = Add-WorkflowNode 'streamfind.array_operations.interpolate' @{} 1900 ($aligned.Count * 550)
    Connect-WorkflowNode $pair 'x' $node 'x'
    Connect-WorkflowNode $pair 'y' $node 'y'
    Connect-WorkflowNode $grid 'grid' $node 'grid'
    $aligned += $node
}
$sample = Add-WorkflowNode 'streamfind.array_operations.stack_rows' @{} 2280 400
$blank = Add-WorkflowNode 'streamfind.array_operations.stack_rows' @{} 2280 2100
foreach ($node in $aligned[0..2]) { Connect-WorkflowNode $node 'values' $sample 'rows' }
foreach ($node in $aligned[3..5]) { Connect-WorkflowNode $node 'values' $blank 'rows' }
$blankStats = Add-WorkflowNode 'streamfind.array_operations.summarize_rows' @{
    mean_pref_label = 'Mean blank'; sd_pref_label = 'Blank SD'
} 2660 2100
Connect-WorkflowNode $blank 'matrix' $blankStats 'matrix'
$correct = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{ pref_label = 'Blank-subtracted replicates' } 3040 700
Connect-WorkflowNode $sample 'matrix' $correct 'matrix'
Connect-WorkflowNode $blankStats 'mean' $correct 'reference'
$correctStats = Add-WorkflowNode 'streamfind.array_operations.summarize_rows' @{
    mean_pref_label = 'Blank-subtracted mean'; sd_pref_label = 'Blank-subtracted SD'
} 3420 700
Connect-WorkflowNode $correct 'matrix' $correctStats 'matrix'
$baseline = Add-WorkflowNode 'streamfind.array_operations.robust_baseline' @{ lambda = 1000000.0; iterations = 30; cutoff = 2.5 } 3800 700
Connect-WorkflowNode $correctStats 'mean' $baseline 'signal'
$final = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{ pref_label = 'Corrected replicates' } 4180 700
Connect-WorkflowNode $correct 'matrix' $final 'matrix'
Connect-WorkflowNode $baseline 'baseline' $final 'reference'
$finalStats = Add-WorkflowNode 'streamfind.array_operations.summarize_rows' @{
    mean_pref_label = 'Final mean'; sd_pref_label = 'Final SD'
} 4560 700
Connect-WorkflowNode $final 'matrix' $finalStats 'matrix'
$peaks = Add-WorkflowNode 'streamfind.array_operations.detect_peaks' @{ relative_height = 0.5 } 4940 700
Connect-WorkflowNode $grid 'grid' $peaks 'x'
Connect-WorkflowNode $finalStats 'mean' $peaks 'signal'
$peak = Add-WorkflowNode 'streamfind.array_operations.highest_peak' @{} 5320 700
Connect-WorkflowNode $peaks 'peaks' $peak 'peaks'
$width = Add-Arithmetic 'subtract' $peak 'right' $peak 'left' 5700 700 'Width at half prominence (min)'

# Publish the aligned curves for each condition as a table for inspection.
$curves = Add-WorkflowNode 'streamfind.converters.arrays_to_table' @{
    column_names = @('time_min', 'blank_mean', 'blank_sd', 'corrected_mean', 'corrected_sd', 'baseline', 'final_mean', 'final_sd')
    column_types = @('real', 'real', 'real', 'real', 'real', 'real', 'real', 'real')
    pref_label = 'Corrected curves'
} 5320 1600
Connect-WorkflowNode $grid 'grid' $curves 'columns'
Connect-WorkflowNode $blankStats 'mean' $curves 'columns'
Connect-WorkflowNode $blankStats 'sd' $curves 'columns'
Connect-WorkflowNode $correctStats 'mean' $curves 'columns'
Connect-WorkflowNode $correctStats 'sd' $curves 'columns'
Connect-WorkflowNode $baseline 'baseline' $curves 'columns'
Connect-WorkflowNode $finalStats 'mean' $curves 'columns'
Connect-WorkflowNode $finalStats 'sd' $curves 'columns'

# Measure each corrected sample using the shared blank and baseline.
foreach ($replicate in 0..2) {
    $row = 5400 + $replicate * 550
    $stack = Add-WorkflowNode 'streamfind.array_operations.stack_rows' @{} 2660 $row
    Connect-WorkflowNode $aligned[$replicate] 'values' $stack 'rows'
    $sub = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{} 3040 $row
    Connect-WorkflowNode $stack 'matrix' $sub 'matrix'
    Connect-WorkflowNode $blankStats 'mean' $sub 'reference'
    $corrected = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{} 3420 $row
    Connect-WorkflowNode $sub 'matrix' $corrected 'matrix'
    Connect-WorkflowNode $baseline 'baseline' $corrected 'reference'
    $signal = Add-WorkflowNode 'streamfind.array_operations.summarize_rows' @{
        mean_pref_label = "Sample $($replicate + 1) corrected"
    } 3800 $row
    Connect-WorkflowNode $corrected 'matrix' $signal 'matrix'
    $candidates = Add-WorkflowNode 'streamfind.array_operations.detect_peaks' @{} 4180 $row
    Connect-WorkflowNode $grid 'grid' $candidates 'x'
    Connect-WorkflowNode $signal 'mean' $candidates 'signal'
    $selected = Add-WorkflowNode 'streamfind.array_operations.highest_peak' @{} 4560 $row
    Connect-WorkflowNode $candidates 'peaks' $selected 'peaks'
    $null = Add-Arithmetic 'subtract' $selected 'right' $selected 'left' 4940 $row "Sample $($replicate + 1) width (min)"
}

# Provisional t0 is the mean of the three raw sample times at minimum signal.
$minima = @()
foreach ($pair in $pairs[0..2]) {
    $node = Add-WorkflowNode 'streamfind.array_operations.paired_extremum' @{ mode = 'minimum' } 1520 ($minima.Count * 550)
    Connect-WorkflowNode $pair 'x' $node 'x'
    Connect-WorkflowNode $pair 'y' $node 'y'
    $minima += $node
}
$sum = Add-Arithmetic 'add' $minima[0] 'coordinate' $minima[1] 'coordinate' 1900 3400 'Sum of first two t0 values'
$sum = Add-Arithmetic 'add' $sum 'value' $minima[2] 'coordinate' 2280 3400 'Sum of t0 values'
$settings = @{}
foreach ($name in @('column_length_mm', 'column_diameter_mm', 'plate_factor', 'four', 'three', 'pi')) {
    $node = Add-WorkflowNode 'streamfind.variables.get_real' @{ name = $name } (3800 + $settings.Count * 380) 3400
    $settings[$name] = $node
}
$t0 = Add-Arithmetic 'divide' $sum 'value' $settings.three 'value' 3040 3400 'Provisional mean t0 (min)'
$velocity = Add-Arithmetic 'divide' $settings.column_length_mm 'value' $t0 'value' 3420 3400 'Velocity (mm/min)'
$ratio = Add-Arithmetic 'divide' $peak 'coordinate' $width 'value' 6080 700 'Retention time / width'
$square = Add-Arithmetic 'multiply' $ratio 'value' $ratio 'value' 6460 700 'Squared ratio'
$plates = Add-Arithmetic 'multiply' $settings.plate_factor 'value' $square 'value' 6840 700 'Plate count'
$height = Add-Arithmetic 'divide' $settings.column_length_mm 'value' $plates 'value' 7220 700 'Plate height (mm)'
$diameterSquared = Add-Arithmetic 'multiply' $settings.column_diameter_mm 'value' $settings.column_diameter_mm 'value' 5700 4000 'Diameter squared'
$area = Add-Arithmetic 'multiply' $diameterSquared 'value' $settings.pi 'value' 6080 4000 'Four times cross-sectional area'
$area = Add-Arithmetic 'divide' $area 'value' $settings.four 'value' 6460 4000 'Column area (mm²)'
$flow = Add-WorkflowNode 'streamfind.inputs.real_value' @{ pref_label = 'Current flow (µL/min)' } 6080 4600
$itemTargets += @{ operation_id = $flow; target_port = 'parameter:value' }
$superficial = Add-Arithmetic 'divide' $flow 'value' $area 'value' 6840 4000 'Superficial velocity (mm/min)'
foreach ($entry in @(
    @{ name = 'velocities'; source = $velocity; port = 'value'; y = 3400 },
    @{ name = 'heights'; source = $height; port = 'value'; y = 700 }
)) {
    $single = Add-WorkflowNode 'streamfind.converters.real_values_to_array' @{} 7600 $entry.y
    Connect-WorkflowNode $entry.source $entry.port $single 'scalars'
    $get = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = $entry.name } 7600 ($entry.y + 250)
    $append = Add-WorkflowNode 'streamfind.array_operations.append_real_arrays' @{} 7980 $entry.y
    Connect-WorkflowNode $get 'values' $append 'arrays'
    Connect-WorkflowNode $single 'values' $append 'arrays'
    $set = Add-WorkflowNode 'streamfind.variables.set_real_array' @{ name = $entry.name } 8360 $entry.y
    Connect-WorkflowNode $append 'values' $set 'values'
    Connect-WorkflowNext $flow $get
    Connect-WorkflowNext $get $set
}
# The current flow is available as a scalar through the Set output.
$lookupFlow = @($ops | Where-Object { $_.operation -eq 'streamfind.array_operations.lookup_real_string' })[0].id
Connect-WorkflowNext $flow $lookupFlow
$body = @{ id = 'analyze_flow'; version = 1; inputs = @(
    @{ id = 'item'; schema = @{ type = 'real' }; targets = $itemTargets }
); outputs = @(); operations = $ops.ToArray(); connections = $edges.ToArray()
    control_connections = $control.ToArray() }
$ops = $rootOps; $edges = $rootEdges; $control = $rootControl
$nodeOffset = 1

Connect-WorkflowNode $flowGet 'values' $loopId 'input:items'
Connect-WorkflowNext $flowGet $loopId
$x = ($loopPosition.x + 450)
$velocityGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'velocities'; pref_label = 'Linear velocity (mm/min)' } $x 0
$heightGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'heights'; pref_label = 'Plate height (mm)' } $x 350
Connect-WorkflowNext $loopId $velocityGet
Connect-WorkflowNext $loopId $heightGet
$fit = Add-WorkflowNode 'streamfind.array_operations.inverse_linear_fit' @{} ($x + 400) 0
Connect-WorkflowNode $velocityGet 'values' $fit 'x'
Connect-WorkflowNode $heightGet 'values' $fit 'y'
$fitTable = Add-WorkflowNode 'streamfind.converters.arrays_to_table' @{
    column_names = @('flow_uL_min', 'velocity_mm_min', 'height_mm', 'fitted_height_mm', 'residual_mm')
    column_types = @('real', 'real', 'real', 'real', 'real')
    pref_label = 'Van Deemter fit results'
} ($x + 800) 0
Connect-WorkflowNode $flowGet 'values' $fitTable 'columns'
Connect-WorkflowNode $velocityGet 'values' $fitTable 'columns'
Connect-WorkflowNode $heightGet 'values' $fitTable 'columns'
Connect-WorkflowNode $fit 'fitted' $fitTable 'columns'
Connect-WorkflowNode $fit 'residuals' $fitTable 'columns'
$workflow = @{
    metadata = @{ name = $ProjectName; workflow_id = $ProjectName; schema_version = 3; version = 1
        definition_revision = 1; description = 'Provisional van Deemter analysis using raw minimum times as t0 and the highest corrected positive peak.' }
    operations = $ops.ToArray(); connections = $edges.ToArray(); control_connections = $control.ToArray()
    subgraphs = @($body); for_each_calls = @(@{ id = $loopId; subgraph_id = 'analyze_flow'; version = 1
        max_iterations = 7; max_work_items = 1000; empty_input_policy = 'fail'; position = $loopPosition })
}
New-StreamfindWorkflowProject -RepositoryRoot $repoRoot -ProjectName $ProjectName -Workflow $workflow `
    -Description $workflow.metadata.description -ServiceEndpoint $ServiceEndpoint -Force:$Force
