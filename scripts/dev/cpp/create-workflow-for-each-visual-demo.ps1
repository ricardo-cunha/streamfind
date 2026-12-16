param(
    [string]$ServiceUrl = 'http://127.0.0.1:8890',
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9._-]*$')]
    [string]$ProjectName = 'for-each-visual-loop-demo'
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$packageBin = Join-Path $repoRoot 'tmp\packaged_build\bin'
$serviceCli = Join-Path $packageBin 'streamfind.exe'
$serviceUri = [Uri]$ServiceUrl
$demoRoot = Join-Path (Join-Path $repoRoot 'tmp\projects') $ProjectName
$fixtureRoot = Join-Path $demoRoot 'fixtures'
$projectPath = Join-Path $demoRoot 'for-each-visual-demo.sf'
$workflowPath = Join-Path $demoRoot 'workflow.json'
$readmePath = Join-Path $demoRoot 'README.md'
$combinedPath = Join-Path $demoRoot 'combined.csv'

function Invoke-Streamfind([string[]]$Arguments) {
    $output = (& $serviceCli @Arguments 2>&1 | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) {
        throw "streamfind $($Arguments -join ' ') failed with exit code $LASTEXITCODE`: $output"
    }
    return $output
}

function Invoke-StreamfindJson([string[]]$Arguments) {
    $output = Invoke-Streamfind $Arguments
    try { return $output | ConvertFrom-Json }
    catch { throw "streamfind $($Arguments -join ' ') did not return JSON: $output" }
}

if (-not (Test-Path -LiteralPath $serviceCli -PathType Leaf)) {
    throw "Packaged service CLI is missing from this worktree: $serviceCli"
}
$projectExists = Test-Path -LiteralPath $projectPath
$listener = Get-NetTCPConnection -LocalPort $serviceUri.Port -State Listen -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not $listener) { throw "No packaged service is listening on port $($serviceUri.Port)." }
$serverProcess = Get-CimInstance Win32_Process -Filter "ProcessId = $($listener.OwningProcess)"
$expectedServer = Join-Path $packageBin 'streamfind-server.exe'
if (-not $serverProcess.ExecutablePath -or
    -not $serverProcess.ExecutablePath.Equals($expectedServer, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Port $($serviceUri.Port) is owned by '$($serverProcess.ExecutablePath)', not this worktree package '$expectedServer'."
}
$health = Invoke-RestMethod -Uri ($ServiceUrl.TrimEnd('/') + '/health') -Method Get
if ($health.health -ne 'healthy') { throw "Packaged service is not healthy at $ServiceUrl." }

New-Item -ItemType Directory -Force -Path $fixtureRoot | Out-Null
$firstCsv = Join-Path $fixtureRoot 'sample-a.csv'
$secondCsv = Join-Path $fixtureRoot 'sample-b.csv'
[System.IO.File]::WriteAllText($firstCsv, "sample;response`nA;10.5`nB;12.0`n", [System.Text.UTF8Encoding]::new($false))
[System.IO.File]::WriteAllText($secondCsv, "sample;response`nC;20.0`nD;22.5`n", [System.Text.UTF8Encoding]::new($false))

$firstCsv = (Resolve-Path -LiteralPath $firstCsv).Path
$secondCsv = (Resolve-Path -LiteralPath $secondCsv).Path
$workflow = [ordered]@{
    metadata = [ordered]@{
        name = 'For each visual review'
        description = 'Read two CSV files in an editable loop body. The loop returns the connected table and first-row record from the final iteration.'
        schema_version = 3
        workflow_id = 'for-each-visual-review'
        version = 1
        definition_revision = 1
    }
    operations = @(
        [ordered]@{ id = 1; operation = 'streamfind.inputs.select_paths'; parameters = @{
            paths = @($firstCsv, $secondCsv); pref_label = 'value'
            definition = 'The selected CSV file paths that supply the loop items.'
        }; position = @{ x = 120; y = 230 } }
        [ordered]@{ id = 2; operation = 'streamfind.inputs.string_value'; parameters = @{
            value = ';'; pref_label = 'CSV delimiter'; definition = 'Field separator used to parse each input file.'
        }; position = @{ x = 120; y = 560 } }
        [ordered]@{ id = 4; operation = 'streamfind.outputs.write_table_csv'; parameters = @{ csv_path = $combinedPath }; position = @{ x = 1180; y = 390 } }
    )
    connections = @(
        @{ source_operation = 1; source_port = 'selected_paths_result'; target_operation = 3; target_port = 'input:items' }
        @{ source_operation = 2; source_port = 'value'; target_operation = 3; target_port = 'input:value' }
        @{ source_operation = 3; source_port = 'output:table'; target_operation = 4; target_port = 'table' }
    )
    subgraphs = @(
        [ordered]@{
            id = 'read_and_summarize_one_csv'
            version = 1
            inputs = @(
                @{ id = 'item'; schema = @{ type = 'string' }; targets = @(@{ operation_id = 10; target_port = 'parameter:csv_input_path' }) }
                @{ id = 'value'; pref_label = 'CSV delimiter'; definition = 'Field separator used to parse each input file.';
                    schema = @{ type = 'string' }; targets = @(@{ operation_id = 10; target_port = 'parameter:delimiter' }) }
            )
            outputs = @(
                @{ id = 'table'; pref_label = 'Current input table'; definition = 'The table read from the current file for this iteration.';
                    schema = @{ type = 'table' }; source_operation = 10; source_port = 'table' }
                @{ id = 'first_record'; pref_label = 'value'; definition = 'The first row of the current CSV input, represented as a JSON object.';
                    schema = @{ type = 'json' }; source_operation = 11; source_port = 'record' }
            )
            operations = @(
                [ordered]@{ id = 10; operation = 'streamfind.inputs.read_csv'; parameters = @{
                    header = $true; encoding = 'utf-8'; pref_label = 'Current input table'
                    definition = 'The table read from the current file for this iteration.'
                }; position = @{ x = 470; y = 260 } }
                [ordered]@{ id = 11; operation = 'streamfind.converters.table_row_to_record'; parameters = @{
                    row_index = 0; pref_label = 'value'
                    definition = 'The selected row represented as a JSON object.'
                }; position = @{ x = 900; y = 500 } }
            )
            connections = @(
                @{ source_operation = 10; source_port = 'table'; target_operation = 11; target_port = 'table' }
            )
        }
    )
    for_each_calls = @(
        [ordered]@{
            id = 3
            subgraph_id = 'read_and_summarize_one_csv'
            version = 1
            max_iterations = 2
            max_work_items = 10
            empty_input_policy = 'fail'
            position = @{ x = 650; y = 380 }
        }
    )
}
[System.IO.File]::WriteAllText($workflowPath, (ConvertTo-Json -InputObject $workflow -Depth 40), [System.Text.UTF8Encoding]::new($false))

if (-not $projectExists) {
    Invoke-Streamfind @('project', 'create', '--project-path', $projectPath) | Out-Null
}
$current = Invoke-StreamfindJson @('workflow', 'get', '--project-path', $projectPath)
$currentWorkflow = if ($current.workflow) { $current.workflow } elseif ($current.metadata) { $current } else { $null }
if (-not $currentWorkflow -or $null -eq $currentWorkflow.metadata.definition_revision) {
    throw "Could not read the initial workflow definition revision from the package CLI response: $($current | ConvertTo-Json -Depth 12 -Compress)"
}
$workflow.metadata.definition_revision = [int]$currentWorkflow.metadata.definition_revision
[System.IO.File]::WriteAllText($workflowPath, (ConvertTo-Json -InputObject $workflow -Depth 40), [System.Text.UTF8Encoding]::new($false))
Invoke-Streamfind @('workflow', 'set', '--project-path', $projectPath, '--workflow-file', $workflowPath) | Out-Null
Invoke-Streamfind @('workflow', 'validate', '--project-path', $projectPath) | Out-Null
$runResult = Invoke-StreamfindJson @('workflow', 'run', '--project-path', $projectPath, '--execution-mode', 'detailed')
$deadline = [DateTime]::UtcNow.AddMinutes(2)
do {
    $execution = Invoke-StreamfindJson @('workflow', 'execution', 'get', '--project-path', $projectPath)
    $executionState = if ($execution.result) { $execution.result.state } else { $execution.state }
    if ($executionState -in @('queued', 'running', 'cancelling')) { Start-Sleep -Milliseconds 300 }
} while ($executionState -in @('queued', 'running', 'cancelling') -and [DateTime]::UtcNow -lt $deadline)
if ($executionState -ne 'completed') {
    throw "Example workflow ended in state '$executionState': $($execution | ConvertTo-Json -Depth 12 -Compress)"
}

$artifacts = Invoke-StreamfindJson @('result', 'list', '--project-path', $projectPath)
$aggregate = @($artifacts | Where-Object {
    $_.producer_operation -eq 'streamfind.inputs.read_csv' -and
    $_.scope_path -like '*iteration:1*' -and $_.status -eq 'published'
}) | Select-Object -Last 1
if (-not $aggregate -or $aggregate.row_count -ne 2) {
    throw "Expected the loop output to be the two-row table from the final iteration. Inventory: $($artifacts | ConvertTo-Json -Depth 8 -Compress)"
}
$rows = @(Import-Csv -LiteralPath $combinedPath)
$expectedSamples = @('C', 'D')
$actualSamples = @($rows | ForEach-Object { $_.sample })
$actualResponses = @($rows | ForEach-Object { [double]$_.response })
if ($rows.Count -ne 2 -or ($actualSamples -join ',') -ne ($expectedSamples -join ',') -or
    ($actualResponses -join ',') -ne '20,22.5') {
    throw "Unexpected final-iteration CSV output: samples=$($actualSamples -join ',') responses=$($actualResponses -join ',')"
}

$lastRecordArtifact = @($artifacts | Where-Object {
    $_.producer_operation -eq 'streamfind.converters.table_row_to_record' -and
    $_.scope_path -like '*iteration:1*' -and $_.status -eq 'published'
}) | Select-Object -Last 1
if (-not $lastRecordArtifact) { throw 'The last iteration did not publish its first-row record.' }
$recordPayload = Invoke-StreamfindJson @('result', 'get', '--project-path', $projectPath,
    '--result-id', $lastRecordArtifact.result_id, '--include-data')
$record = @($recordPayload) | Select-Object -First 1
if ($record.data.sample -ne 'C') {
    throw "The first_record output should be the last iteration's record C; received $($record.data | ConvertTo-Json -Compress)."
}

$readme = @(
    '# For each visual review'
    ''
    "Open for-each-visual-demo.sf in the packaged app at $ServiceUrl."
    ''
    'The parent canvas shows the **value** output from **Select paths** and **String value** feeding **For each**.'
    'Each iteration reads its own CSV. The loop exposes the connected **Current input table**'
    'and **value** output from Table row to JSON for the final iteration; it does not append outputs automatically.'
    ''
    'Open the loop body with its edit-body control. The visual body has typed `item` and'
    '`CSV delimiter` inputs, **Read CSV**, **Table row to JSON**, and typed output boundaries.'
    'The item is passed to the reader path parameter.'
    'The delimiter comes from a labeled **String value** capture and connects directly to the reader parameter.'
    ''
    'Fixtures are in `fixtures/`. A successful run writes `combined.csv` here.'
    'The final table contains C/20.0 and D/22.5, the rows from the last iteration.'
    'The final JSON output is labelled **value** and describes sample C from the last iteration.'
    ''
    "Project: $projectPath"
    "Workflow JSON: $workflowPath"
) -join [Environment]::NewLine
[System.IO.File]::WriteAllText($readmePath, $readme, [System.Text.UTF8Encoding]::new($false))

Write-Output "Project: $projectPath"
Write-Output "Workflow: $workflowPath"
Write-Output "Fixtures: $fixtureRoot"
Write-Output "Final-iteration table: $combinedPath (2 rows)"
Write-Output 'For each output behavior: connected outputs come from the final iteration.'
Write-Output 'First-record output: verified as sample C from the last iteration.'
