param(
    [string]$ServiceUrl = 'http://127.0.0.1:8890'
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$packageBin = Join-Path $repoRoot 'tmp\packaged_build\bin'
$serviceCli = Join-Path $packageBin 'streamfind.exe'
$serviceUri = [Uri]$ServiceUrl
$sessionId = 'workflow_bounded_iteration_' + [Guid]::NewGuid().ToString('N').Substring(0, 10)
$runRoot = Join-Path $repoRoot ('tmp\projects\workflow-bounded-iteration-' + $sessionId)
$fixtureRoot = Join-Path $runRoot 'input'
$projectPath = Join-Path $runRoot 'manifest-collection.sf'
$projectCreated = $false

function Invoke-JsonPost([string]$Uri, [object]$Body) {
    $json = ConvertTo-Json -InputObject $Body -Depth 50 -Compress
    return Invoke-RestMethod -Uri $Uri -Method Post -ContentType 'application/json' -Body $json
}

try {
    if (-not (Test-Path -LiteralPath $serviceCli -PathType Leaf)) {
        throw "Packaged service CLI is missing from this worktree: $serviceCli"
    }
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
    $firstFile = Join-Path $fixtureRoot 'a.csv'
    $secondFile = Join-Path $fixtureRoot 'b.csv'
    $utf16WithBom = [System.Text.UnicodeEncoding]::new($false, $true)
    [System.IO.File]::WriteAllText($firstFile, "1`t10`n2`t20`n", $utf16WithBom)
    [System.IO.File]::WriteAllText($secondFile, "3`t30`n4`t40`n", $utf16WithBom)
    $expectedPaths = @((Resolve-Path $firstFile).Path, (Resolve-Path $secondFile).Path)

    Invoke-JsonPost ($ServiceUrl.TrimEnd('/') + '/projects') @{
        mode = 'create'; session_id = $sessionId; project_path = $projectPath
    } | Out-Null
    $projectCreated = $true

    $workflow = @{
        metadata = @{
            name = 'Bounded iteration CSV integration'
            description = 'Read a keyed file manifest and return the connected table from the final iteration.'
            schema_version = 3
            workflow_id = $sessionId
            version = 1
            definition_revision = 1
        }
        operations = @(
            @{ id = 1; operation = 'streamfind.inputs.list_files'; parameters = @{
                root = $fixtureRoot; pattern = '*.csv'; recursive = $false
                case_sensitive = $true; allow_empty = $false; absolute_paths = $true
            } }
        )
        connections = @(
            @{ source_operation = 1; source_port = 'discovered_file_paths_result'
               target_operation = 2; target_port = 'input:items' }
        )
        subgraphs = @(
            @{
                id = 'read_one_csv'; version = 1
                inputs = @(
                    @{ id = 'item'; schema = @{ type = 'string' }; targets = @(
                        @{ operation_id = 10; target_port = 'parameter:csv_input_path' }
                    ) }
                    @{ id = 'index'; schema = @{ type = 'integer' }; targets = @(
                        @{ operation_id = 20; target_port = 'left' }
                    ) }
                    @{ id = 'key'; schema = @{ type = 'string' }; targets = @(
                        @{ operation_id = 30; target_port = 'left' }
                    ) }
                )
                outputs = @(
                    @{ id = 'table'; schema = @{ type = 'table' }; source_operation = 10;
                       source_port = 'table'; pref_label = 'Final iteration table';
                       definition = 'The table read from the final manifest item.' }
                )
                operations = @(
                    @{ id = 10; operation = 'streamfind.inputs.read_csv'; parameters = @{
                        header = $false; delimiter = "`t"; encoding = 'utf-16'
                        column_names = @('x', 'y'); column_types = @('real', 'real')
                        pref_label = 'Final iteration table'
                        definition = 'The table read from the final manifest item.'
                    } }
                    @{ id = 20; operation = 'streamfind.operators.equal'; parameters = @{} }
                    @{ id = 21; operation = 'streamfind.inputs.constant_value'; parameters = @{ value = 0 } }
                    @{ id = 30; operation = 'streamfind.operators.equal'; parameters = @{} }
                    @{ id = 31; operation = 'streamfind.inputs.constant_value'; parameters = @{ value = '' } }
                )
                connections = @(
                    @{ source_operation = 21; source_port = 'value'
                       target_operation = 20; target_port = 'right' }
                    @{ source_operation = 31; source_port = 'value'
                       target_operation = 30; target_port = 'right' }
                )
            }
        )
        for_each_calls = @(
            @{ id = 2; subgraph_id = 'read_one_csv'; version = 1
               max_iterations = 2; max_work_items = 20
               empty_input_policy = 'fail'; key_values = @('series-a', 'series-b') }
        )
    }

    Invoke-JsonPost ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/workflow") $workflow | Out-Null
    $validation = Invoke-JsonPost ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/workflow/validate") @{
        workflow = $workflow
    }
    if ($validation.valid -eq $false) {
        throw "Workflow validation failed: $($validation | ConvertTo-Json -Depth 20 -Compress)"
    }
    Invoke-JsonPost ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/workflow/run") @{
        execution_mode = 'detailed'
    } | Out-Null

    $deadline = [DateTime]::UtcNow.AddMinutes(3)
    do {
        Start-Sleep -Milliseconds 300
        $state = Invoke-RestMethod -Uri ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/workflow/state")
    } while ($state.state -in @('queued', 'running', 'cancelling') -and [DateTime]::UtcNow -lt $deadline)
    if ($state.state -ne 'completed') {
        throw "Workflow ended in state '$($state.state)': $($state | ConvertTo-Json -Depth 20 -Compress)"
    }

    $inventory = Invoke-RestMethod -Uri ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/results")
    $aggregate = @($inventory.results | Where-Object {
        $_.producer_operation -eq 'streamfind.inputs.read_csv' -and
        $_.scope_path -like '*iteration:1*' -and $_.status -eq 'published'
    }) | Select-Object -Last 1
    if (-not $aggregate) { throw 'The last iteration did not publish its connected table output.' }
    $columnNames = @($aggregate.schema | ForEach-Object { $_.name })
    if (($columnNames -join ',') -ne 'x,y') {
        throw "Appended table should preserve only the input columns x,y; columns were: $($columnNames -join ', ')."
    }
    $page = Invoke-JsonPost ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId/results/data") @{
        result_id = $aggregate.result_id; mode = 'detail'; offset = 0; limit = 20
    }
    $rows = @($page.rows)
    if ($rows.Count -ne 2) { throw "Expected two rows from the final iteration, received $($rows.Count)." }
    $actualX = @($rows | ForEach-Object { [double]$_.x })
    $actualY = @($rows | ForEach-Object { [double]$_.y })
    if (($actualX -join ',') -ne '3,4' -or ($actualY -join ',') -ne '30,40') {
        throw "Final-iteration row order or values changed: x=$($actualX -join ',') y=$($actualY -join ',')"
    }

    $evidence = [ordered]@{
        service_url = $ServiceUrl
        package_server = $serverProcess.ExecutablePath
        project_path = $projectPath
        fixture_paths = $expectedPaths
        result_id = $aggregate.result_id
        columns = $columnNames
        row_count = $rows.Count
        x = $actualX
        y = $actualY
    }
    $evidencePath = Join-Path $repoRoot ('tmp\logs\workflow-bounded-iteration-' + $sessionId + '.json')
    $evidence | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $evidencePath -Encoding utf8
    Write-Host "Bounded iteration CSV integration passed."
    Write-Host "  Project: $projectPath"
    Write-Host "  Result:  $($aggregate.result_id) ($($rows.Count) rows)"
    Write-Host "  Evidence: $evidencePath"
}
finally {
    if ($projectCreated) {
        try {
            Invoke-RestMethod -Uri ($ServiceUrl.TrimEnd('/') + "/projects/$sessionId") -Method Delete | Out-Null
        } catch {
            Write-Warning "Could not close integration project '$sessionId': $($_.Exception.Message)"
        }
    }
}
