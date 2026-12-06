[CmdletBinding()]
param(
    [string]$RelativePath = 'mass_spec\basic_tof\00_tof_s_is_pos_cent-r001.mzML',
    [switch]$SkipBuild
)

. (Join-Path $PSScriptRoot '..\..\shared\mcp-common.ps1')
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$dataRoot = Get-StreamfindDataRoot $repoRoot
$dataFile = Join-Path $dataRoot $RelativePath
if (-not (Test-Path $dataFile -PathType Leaf)) {
    throw "Required test data file not found: $dataFile"
}

if (-not $SkipBuild) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'scripts\build\cpp\build-cpp.ps1') -Clean -Config Release
    if ($LASTEXITCODE -ne 0) { throw "C++ build failed ($LASTEXITCODE)" }
}

$executable = Get-BackendMcpExecutable -RepositoryRoot $repoRoot
$catalogue = Join-Path $repoRoot 'tmp\build\windows\core\semantic_catalogue\catalogue.duckdb'
$database = Join-Path $repoRoot 'tmp\projects\streamfind-cpp-data-script.sf'
$projectId = 'data-cpp'
$analysisName = [System.IO.Path]::GetFileNameWithoutExtension($dataFile)
New-Item -ItemType Directory -Force -Path (Split-Path $database -Parent) | Out-Null
Remove-Item -Force -Recurse -ErrorAction SilentlyContinue $database
$env:STREAMFIND_CATALOGUE = $catalogue
$env:PATH = (Join-Path $repoRoot 'tmp\build\windows\core\tests') + ';' + $env:PATH

$process = Start-StreamfindMcp -Executable $executable -Catalogue $catalogue
try {
    Initialize-Mcp $process | Out-Null
    $tools = Send-McpRequest $process @{
        jsonrpc = '2.0'; id = 2; method = 'tools/list'; params = @{}
    }
    if ($tools.PSObject.Properties.Name -contains 'error' -and $null -ne $tools.error) {
        throw "tools/list failed: $($tools.error.message)"
    }
    $toolNames = @($tools.result.tools | ForEach-Object { $_.name })
    if ($toolNames -notcontains 'mass_spec.add_analyses') {
        throw 'mass_spec.add_analyses is not advertised by the built MCP server'
    }

    Invoke-McpTool $process 3 'create' @{
        project_path = $database
        plugin = 'mass_spec'
    } | Out-Null
    $added = Invoke-McpTool $process 4 'mass_spec.add_analyses' @{
        project_path = $database
        analyses = @(@{ path = $dataFile })
    }
    if ([int]$added.row_count -ne 1) {
        throw "Expected one parsed analysis, received $($added.row_count)"
    }
    $info = Invoke-McpTool $process 5 'mass_spec.base.get_analyses' @{
        project_path = $database
    }
    if ([int]$info.row_count -ne 1) {
        throw "Expected one persisted analysis, received $($info.row_count)"
    }
    $headers = Invoke-McpTool $process 6 'mass_spec.base.get_spectra_headers' @{
        project_path = $database
        analysis_names = @($analysisName)
    }
    if ([int]$headers.row_count -le 0) {
        throw 'Parsed source produced no spectrum headers'
    }
    $firstHeader = [ordered]@{}
    foreach ($column in $headers.columns.PSObject.Properties) {
        $values = @($column.Value)
        $firstHeader[$column.Name] = if ($values.Count -gt 0) { $values[0] } else { $null }
    }
    Write-Host ("First spectra header row: " + ($firstHeader | ConvertTo-Json -Compress -Depth 20))
    Write-Host "C++ data test passed: $RelativePath ($($headers.row_count) spectrum headers)."
} finally {
    Stop-StreamfindMcp $process
    Remove-Item -Force -Recurse -ErrorAction SilentlyContinue $database
}
