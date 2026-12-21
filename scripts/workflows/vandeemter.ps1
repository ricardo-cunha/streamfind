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

# Move a set of operations into a versioned function and bind its crossing edges.
function ConvertTo-AnalysisFunction($name, $members, $inputPorts, $outputPorts, $x, $y) {
    $selected = [Collections.Generic.HashSet[int]]::new()
    foreach ($member in $members) { [void]$selected.Add([int]$member) }
    $allIds = @($ops | ForEach-Object { $_.id }) + @($calls | ForEach-Object { $_.id })
    $callId = [int](($allIds | Measure-Object -Maximum).Maximum) + 1
    $innerEdges = @(); $outerEdges = @(); $targets = @{}
    foreach ($edge in $edges) {
        $insideSource = $selected.Contains([int]$edge.source_operation)
        $insideTarget = $selected.Contains([int]$edge.target_operation)
        $key = "$($edge.source_operation):$($edge.source_port)"
        if ($insideSource -and $insideTarget) { $innerEdges += $edge; continue }
        if ($insideTarget) {
            if (-not $inputPorts.ContainsKey($key)) { throw "Missing $name input $key" }
            $port = $inputPorts[$key]
            if (-not $targets.ContainsKey($key)) { $targets[$key] = @() }
            $targets[$key] += @{ operation_id = $edge.target_operation; target_port = $edge.target_port }
        } elseif ($insideSource) {
            if (-not $outputPorts.ContainsKey($key)) { throw "Missing $name output $key" }
            $outerEdges += @{ source_operation = $callId; source_port = "output:$($outputPorts[$key].id)"
                target_operation = $edge.target_operation; target_port = $edge.target_port }
        } else { $outerEdges += $edge }
    }
    foreach ($key in $targets.Keys) {
        $sourceId, $sourcePort = $key.Split(':', 2)
        $outerEdges += @{ source_operation = [int]$sourceId; source_port = $sourcePort
            target_operation = $callId; target_port = "input:$($inputPorts[$key].id)" }
    }
    $innerControl = @(); $outerControl = @()
    foreach ($edge in $control) {
        $insideSource = $selected.Contains([int]$edge.source_operation)
        $insideTarget = $selected.Contains([int]$edge.target_operation)
        if ($insideSource -and $insideTarget) { $innerControl += $edge; continue }
        $outerControl += @{ source_operation = $(if ($insideSource) { $callId } else { $edge.source_operation })
            source_port = $edge.source_port
            target_operation = $(if ($insideTarget) { $callId } else { $edge.target_operation })
            target_port = $edge.target_port }
    }
    $innerOps = @($ops | Where-Object { $selected.Contains([int]$_.id) } | Sort-Object { $_.id })
    $innerCalls = @($calls | Where-Object { $selected.Contains([int]$_.id) } | Sort-Object { $_.id })
    if ($innerOps.Count + $innerCalls.Count -ne $selected.Count) { throw "Unknown operation in $name" }
    $innerNodes = @($innerOps) + @($innerCalls) | Sort-Object { $_.id }
    for ($index = 0; $index -lt $innerNodes.Count; $index++) {
        $innerNodes[$index].position = @{ x = 380 * ($index + 1); y = 0 }
    }
    $inputs = @($inputPorts.Keys | Sort-Object | Where-Object { $targets.ContainsKey($_) } | ForEach-Object {
        $port = $inputPorts[$_]; @{ id = $port.id; pref_label = $port.label; schema = $port.schema; targets = $targets[$_] }
    })
    $outputs = @($outputPorts.Keys | Sort-Object | ForEach-Object {
        $sourceId, $sourcePort = $_.Split(':', 2); $port = $outputPorts[$_]
        @{ id = $port.id; pref_label = $port.label; schema = $port.schema
            source_operation = [int]$sourceId; source_port = $sourcePort }
    })
    $definition = @{ id = $name; version = 1; inputs = $inputs; outputs = $outputs
        operations = $innerOps; connections = $innerEdges; control_connections = $innerControl
        subgraph_calls = $innerCalls }
    $remaining = @($ops | Where-Object { -not $selected.Contains([int]$_.id) })
    $ops.Clear(); $ops.AddRange([object[]]$remaining)
    $edges.Clear(); $edges.AddRange([object[]]$outerEdges)
    $control.Clear(); $control.AddRange([object[]]$outerControl)
    $remainingCalls = @($calls | Where-Object { -not $selected.Contains([int]$_.id) })
    $calls.Clear(); $calls.AddRange([object[]]$remainingCalls)
    $calls.Add(@{ id = $callId; subgraph_id = $name; version = 1; position = @{ x = $x; y = $y } })
    $script:nodeOffset = $callId - $ops.Count
    return @{ definition = $definition; call = $callId }
}
function New-FunctionPort($id, $label, $schema) { @{ id = $id; label = $label; schema = $schema } }
$realSchema = @{ type = 'real' }
$arraySchema = @{ type = 'array'; items = $realSchema }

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
$previous = Add-WorkflowNode 'streamfind.variables.create_real_array' @{
    name = 'flow_rates'; value = $flows; definition = 'Volumetric flow rate in µL/min.'
} 0 0
foreach ($setting in @(
    @{ name = 'column_length_mm'; value = 3.0; label = 'Column length in mm.' },
    @{ name = 'column_diameter_mm'; value = 0.35; label = 'Column internal diameter in mm.' },
    @{ name = 'half_height'; value = 0.5; label = 'Half prominence fraction.' },
    @{ name = 'plate_factor'; value = 5.54; label = 'Half-height plate factor.' },
    @{ name = 'four'; value = 4.0; label = 'Factor four.' },
    @{ name = 'three'; value = 3.0; label = 'Factor three.' },
    @{ name = 'pi'; value = [Math]::PI; label = 'Circle constant pi.' }
)) {
    $create = Add-WorkflowNode 'streamfind.variables.create_real' @{
        name = $setting.name; value = $setting.value; definition = $setting.label
    } ($ops.Count * 380) 0
    Connect-WorkflowNext $previous $create
    $previous = $create
}
foreach ($name in @('velocities', 'heights')) {
    $create = Add-WorkflowNode 'streamfind.variables.create_real_array' @{
        name = $name; value = @(); definition = "Collected $name."
    } ($ops.Count * 380) 0
    Connect-WorkflowNext $previous $create
    $previous = $create
}
$flowGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'flow_rates' } ($ops.Count * 380) 0
Connect-WorkflowNext $previous $flowGet
$loopId = $ops.Count + 1
$loopPosition = @{ x = ($ops.Count * 380); y = 0 }

$rootOps = $ops; $rootEdges = $edges; $rootControl = $control
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
$control = [Collections.Generic.List[object]]::new()
$calls = [Collections.Generic.List[object]]::new()

# One reusable function reads and prepares any chromatogram. Each call binds
# its own path and exposes the two typed numeric arrays.
$read = Add-WorkflowNode 'streamfind.inputs.read_csv' @{
    header = $false; delimiter = "`t"; encoding = 'utf-16'
    column_names = @('x', 'y'); column_types = @('real', 'real')
    pref_label = 'Chromatogram'
} 0 0
$xy = Add-WorkflowNode 'streamfind.converters.table_xy_to_arrays' @{
    x_column = 'x'; y_column = 'y'; null_policy = 'drop_pair'
    x_values_pref_label = 'Time (min)'; y_values_pref_label = 'Signal'
    x_values_definition = 'First CSV column, time in minutes.'
    y_values_definition = 'Second CSV column, detector signal.'
} 380 0
Connect-WorkflowNode $read 'table' $xy 'table'
$readTrace = @{ id = 'read_trace'; version = 1
    inputs = @(@{ id = 'path'; pref_label = 'CSV path'; schema = @{ type = 'string' }
        targets = @(@{ operation_id = $read; target_port = 'parameter:csv_input_path' }) })
    outputs = @(
        @{ id = 'x'; pref_label = 'Time (min)'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            source_operation = $xy; source_port = 'x_values' },
        @{ id = 'y'; pref_label = 'Signal'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            source_operation = $xy; source_port = 'y_values' }
    )
    operations = $ops.ToArray(); connections = $edges.ToArray() }
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
# Preparation calls the reader, so the loop exercises nested function calls.
$nodeOffset = 1
$prepared = Add-WorkflowNode 'streamfind.array_operations.prepare_pair' @{} 380 0
Connect-WorkflowNode 1 'output:x' $prepared 'x'
Connect-WorkflowNode 1 'output:y' $prepared 'y'
$prepareTrace = @{ id = 'prepare_trace'; version = 1
    inputs = @(@{ id = 'path'; pref_label = 'CSV path'; schema = @{ type = 'string' }
        targets = @(@{ operation_id = 1; target_port = 'input:path' }) })
    outputs = @(
        @{ id = 'x'; pref_label = 'Time (min)'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            source_operation = $prepared; source_port = 'x' },
        @{ id = 'y'; pref_label = 'Signal'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            source_operation = $prepared; source_port = 'y' }
    )
    operations = $ops.ToArray(); connections = $edges.ToArray()
    subgraph_calls = @(@{ id = 1; subgraph_id = 'read_trace'; version = 1
        position = @{ x = 0; y = 0 } }) }
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
$nodeOffset = 0
$itemTargets = @()
$pairs = @()
foreach ($role in @('sample', 'blank')) {
    foreach ($replicate in 1..3) {
        $row = $pairs.Count * 550
        $lookup = Add-WorkflowNode 'streamfind.array_operations.lookup_real_string' @{
            keys = $flows; values = $pathsByTrace["$role-$replicate"]; pref_label = "$role $replicate path"
        } 0 $row
        $itemTargets += @{ operation_id = $lookup; target_port = 'parameter:key' }
        $pair = $ops.Count + 1 + $nodeOffset
        $nodeOffset++
        $calls.Add(@{ id = $pair; subgraph_id = 'prepare_trace'; version = 1
            position = @{ x = 380; y = $row } })
        Connect-WorkflowNode $lookup 'value' $pair 'input:path'
        $pairs += $pair
    }
}
$grid = Add-WorkflowNode 'streamfind.array_operations.common_grid' @{ pref_label = 'Common time (min)' } 1520 1200
foreach ($pair in $pairs) { Connect-WorkflowNode $pair 'output:x' $grid 'coordinates' }
$aligned = @()
foreach ($pair in $pairs) {
    $node = Add-WorkflowNode 'streamfind.array_operations.interpolate' @{} 1900 ($aligned.Count * 550)
    Connect-WorkflowNode $pair 'output:x' $node 'x'
    Connect-WorkflowNode $pair 'output:y' $node 'y'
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

# Measure one sample using the shared blank and baseline.
$analysisOps = $ops; $analysisEdges = $edges
$ops = [Collections.Generic.List[object]]::new()
$edges = [Collections.Generic.List[object]]::new()
$nodeOffset = 0
$stack = Add-WorkflowNode 'streamfind.array_operations.stack_rows' @{} 380 0
$sub = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{} 760 0
Connect-WorkflowNode $stack 'matrix' $sub 'matrix'
$corrected = Add-WorkflowNode 'streamfind.array_operations.subtract_reference' @{} 1140 0
Connect-WorkflowNode $sub 'matrix' $corrected 'matrix'
$signal = Add-WorkflowNode 'streamfind.array_operations.summarize_rows' @{
    mean_pref_label = 'Corrected sample'
} 1520 0
Connect-WorkflowNode $corrected 'matrix' $signal 'matrix'
$candidates = Add-WorkflowNode 'streamfind.array_operations.detect_peaks' @{} 1900 0
Connect-WorkflowNode $signal 'mean' $candidates 'signal'
$selected = Add-WorkflowNode 'streamfind.array_operations.highest_peak' @{} 2280 0
Connect-WorkflowNode $candidates 'peaks' $selected 'peaks'
$sampleWidth = Add-Arithmetic 'subtract' $selected 'right' $selected 'left' 2660 0 'Width at half prominence (min)'
$measureSample = @{ id = 'measure_sample'; version = 1
    inputs = @(
        @{ id = 'values'; pref_label = 'Aligned sample'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            targets = @(@{ operation_id = $stack; target_port = 'rows' }) },
        @{ id = 'blank'; pref_label = 'Mean blank'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            targets = @(@{ operation_id = $sub; target_port = 'reference' }) },
        @{ id = 'baseline'; pref_label = 'Baseline'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            targets = @(@{ operation_id = $corrected; target_port = 'reference' }) },
        @{ id = 'grid'; pref_label = 'Time grid'; schema = @{ type = 'array'; items = @{ type = 'real' } }
            targets = @(@{ operation_id = $candidates; target_port = 'x' }) }
    )
    outputs = @(@{ id = 'width'; pref_label = 'Width at half prominence (min)'; schema = @{ type = 'real' }
        source_operation = $sampleWidth; source_port = 'value' })
    operations = $ops.ToArray(); connections = $edges.ToArray() }
$ops = $analysisOps; $edges = $analysisEdges; $nodeOffset = $pairs.Count

# Reuse the same measurement function for each sample replicate.
foreach ($replicate in 0..2) {
    $row = 5400 + $replicate * 550
    $call = $ops.Count + 1 + $nodeOffset
    $nodeOffset++
    $calls.Add(@{ id = $call; subgraph_id = 'measure_sample'; version = 1
        position = @{ x = 2660; y = $row } })
    Connect-WorkflowNode $aligned[$replicate] 'values' $call 'input:values'
    Connect-WorkflowNode $blankStats 'mean' $call 'input:blank'
    Connect-WorkflowNode $baseline 'baseline' $call 'input:baseline'
    Connect-WorkflowNode $grid 'grid' $call 'input:grid'
}

# Provisional t0 is the mean of the three raw sample times at minimum signal.
$minima = @()
foreach ($pair in $pairs[0..2]) {
    $node = Add-WorkflowNode 'streamfind.array_operations.paired_extremum' @{ mode = 'minimum' } 1520 ($minima.Count * 550)
    Connect-WorkflowNode $pair 'output:x' $node 'x'
    Connect-WorkflowNode $pair 'output:y' $node 'y'
    $minima += $node
}
$sum = Add-Arithmetic 'add' $minima[0] 'coordinate' $minima[1] 'coordinate' 1900 3400 'Sum of first two t0 values'
$partialSum = $sum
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

# Collapse the analytical stages into typed, reusable functions. Preserve all
# published intermediate curves and the explicit variable-update sequence.
$alignInputs = @{}; $alignOutputs = @{}
for ($index = 0; $index -lt $pairs.Count; $index++) {
    foreach ($axis in @('x', 'y')) {
        $alignInputs["$($pairs[$index]):output:$axis"] = New-FunctionPort "trace$($index + 1)_$axis" "Trace $($index + 1) $axis" $arraySchema
    }
    $alignOutputs["$($aligned[$index]):values"] = New-FunctionPort "trace$($index + 1)" "Aligned trace $($index + 1)" $arraySchema
}
$alignOutputs["${grid}:grid"] = New-FunctionPort 'grid' 'Common time (min)' $arraySchema
$alignFunction = ConvertTo-AnalysisFunction 'align_traces' (@($grid) + $aligned) $alignInputs $alignOutputs 1520 1200

$baselineInputs = @{}
foreach ($index in 0..5) {
    $baselineInputs["$($alignFunction.call):output:trace$($index + 1)"] = New-FunctionPort "trace$($index + 1)" "Aligned trace $($index + 1)" $arraySchema
}
$baselineOutputs = @{
    "${blankStats}:mean" = New-FunctionPort 'blank_mean' 'Mean blank' $arraySchema
    "${blankStats}:sd" = New-FunctionPort 'blank_sd' 'Blank SD' $arraySchema
    "${correctStats}:mean" = New-FunctionPort 'corrected_mean' 'Blank-subtracted mean' $arraySchema
    "${correctStats}:sd" = New-FunctionPort 'corrected_sd' 'Blank-subtracted SD' $arraySchema
    "${baseline}:baseline" = New-FunctionPort 'baseline' 'Baseline' $arraySchema
    "${finalStats}:mean" = New-FunctionPort 'final_mean' 'Final mean' $arraySchema
    "${finalStats}:sd" = New-FunctionPort 'final_sd' 'Final SD' $arraySchema
}
$baselineFunction = ConvertTo-AnalysisFunction 'correct_baseline' @($sample, $blank, $blankStats, $correct, $correctStats, $baseline, $final, $finalStats) $baselineInputs $baselineOutputs 2660 700

$plateOutputs = @{ "${height}:value" = New-FunctionPort 'height' 'Plate height (mm)' $realSchema }

$loadMembers = @($pairs)
$lookupIds = @($itemTargets | Where-Object { $_.target_port -eq 'parameter:key' } | ForEach-Object { $_.operation_id })
$loadMembers += $lookupIds
$loadOutputs = @{}
foreach ($index in 0..5) {
    foreach ($axis in @('x', 'y')) {
        $loadOutputs["$($pairs[$index]):output:$axis"] = New-FunctionPort "trace$($index + 1)_$axis" "Trace $($index + 1) $axis" $arraySchema
    }
}
$loadFunction = ConvertTo-AnalysisFunction 'load_traces' $loadMembers @{} $loadOutputs 380 1200
$loadFunction.definition.inputs = @(@{ id = 'flow'; pref_label = 'Flow rate (µL/min)'; schema = $realSchema
    targets = @($lookupIds | ForEach-Object { @{ operation_id = $_; target_port = 'parameter:key' } }) })
$itemTargets = @($itemTargets | Where-Object { $_.target_port -ne 'parameter:key' }) + @(
    @{ operation_id = $loadFunction.call; target_port = 'input:flow' })

$peakInputs = @{
    "$($alignFunction.call):output:grid" = New-FunctionPort 'grid' 'Common time (min)' $arraySchema
    "$($baselineFunction.call):output:final_mean" = New-FunctionPort 'signal' 'Final mean' $arraySchema
}
$peakOutputs = @{
    "${peak}:coordinate" = New-FunctionPort 'retention' 'Retention time' $realSchema
    "${width}:value" = New-FunctionPort 'width' 'Width at half prominence' $realSchema
}
$peakFunction = ConvertTo-AnalysisFunction 'measure_peak' @($peaks, $peak, $width) $peakInputs $peakOutputs 5700 700

$plateInputs = @{
    "$($peakFunction.call):output:retention" = New-FunctionPort 'retention' 'Retention time' $realSchema
    "$($peakFunction.call):output:width" = New-FunctionPort 'width' 'Width at half prominence' $realSchema
    "$($settings.plate_factor):value" = New-FunctionPort 'factor' 'Half-height plate factor' $realSchema
    "$($settings.column_length_mm):value" = New-FunctionPort 'length' 'Column length (mm)' $realSchema
}
$plateFunction = ConvertTo-AnalysisFunction 'calculate_plate_height' @($ratio, $square, $plates, $height) $plateInputs $plateOutputs 6080 700

$velocityInputs = @{
    "$($loadFunction.call):output:trace1_x" = New-FunctionPort 'x1' 'Sample 1 time' $arraySchema
    "$($loadFunction.call):output:trace1_y" = New-FunctionPort 'y1' 'Sample 1 signal' $arraySchema
    "$($loadFunction.call):output:trace2_x" = New-FunctionPort 'x2' 'Sample 2 time' $arraySchema
    "$($loadFunction.call):output:trace2_y" = New-FunctionPort 'y2' 'Sample 2 signal' $arraySchema
    "$($loadFunction.call):output:trace3_x" = New-FunctionPort 'x3' 'Sample 3 time' $arraySchema
    "$($loadFunction.call):output:trace3_y" = New-FunctionPort 'y3' 'Sample 3 signal' $arraySchema
    "$($settings.three):value" = New-FunctionPort 'three' 'Replicate count' $realSchema
    "$($settings.column_length_mm):value" = New-FunctionPort 'length' 'Column length (mm)' $realSchema
}
$velocityOutputs = @{ "${velocity}:value" = New-FunctionPort 'velocity' 'Velocity (mm/min)' $realSchema }
$velocityFunction = ConvertTo-AnalysisFunction 'calculate_velocity' (@($minima) + @($partialSum, $sum, $t0, $velocity)) $velocityInputs $velocityOutputs 3420 3400

# Keep the parent canvas readable. Function bodies retain their own layout.
$stagePositions = @{
    load_traces = @(380, 700); align_traces = @(760, 700); correct_baseline = @(1140, 700)
    measure_peak = @(1520, 0); calculate_plate_height = @(1900, 0); calculate_velocity = @(1520, 1500)
}
foreach ($call in $calls) {
    if ($stagePositions.ContainsKey($call.subgraph_id)) {
        $position = $stagePositions[$call.subgraph_id]
        $call.position = @{ x = $position[0]; y = $position[1] }
    } elseif ($call.subgraph_id -eq 'measure_sample') {
        $index = [array]::IndexOf(@($calls | Where-Object subgraph_id -eq 'measure_sample'), $call)
        $call.position = @{ x = 1520; y = 400 + 350 * $index }
    }
}

$body = @{ id = 'analyze_flow'; version = 1; inputs = @(
    @{ id = 'item'; schema = @{ type = 'real' }; targets = $itemTargets }
); outputs = @(); operations = $ops.ToArray(); connections = $edges.ToArray()
    control_connections = $control.ToArray(); subgraph_calls = $calls.ToArray() }
$ops = $rootOps; $edges = $rootEdges; $control = $rootControl
$nodeOffset = 1

Connect-WorkflowNode $flowGet 'values' $loopId 'input:items'
Connect-WorkflowNext $flowGet $loopId
$x = ($loopPosition.x + 450)
$velocityGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'velocities' } $x 0
$heightGet = Add-WorkflowNode 'streamfind.variables.get_real_array' @{ name = 'heights' } $x 350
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
    subgraphs = @($body, $prepareTrace, $readTrace, $measureSample, $alignFunction.definition, $baselineFunction.definition,
        $plateFunction.definition, $loadFunction.definition, $peakFunction.definition, $velocityFunction.definition); for_each_calls = @(@{ id = $loopId; subgraph_id = 'analyze_flow'; version = 1
        max_iterations = 7; max_work_items = 1000; empty_input_policy = 'fail'; position = $loopPosition })
}
New-StreamfindWorkflowProject -RepositoryRoot $repoRoot -ProjectName $ProjectName -Workflow $workflow `
    -Description $workflow.metadata.description -ServiceEndpoint $ServiceEndpoint -Force:$Force
