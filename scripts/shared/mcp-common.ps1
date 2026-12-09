Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$isWindowsPlatform = [Environment]::OSVersion.Platform -eq [PlatformID]::Win32NT

function Start-StreamfindMcp {
    param(
        [Parameter(Mandatory = $true)][string]$Executable,
        [Parameter(Mandatory = $true)][string]$Catalogue
    )

    if (-not (Test-Path $Executable -PathType Leaf)) {
        throw "MCP executable not found: $Executable"
    }
    if (-not (Test-Path $Catalogue -PathType Leaf)) {
        throw "Catalogue not found: $Catalogue"
    }

    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $Executable
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardInput = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    $startInfo.StandardInputEncoding = $utf8
    $startInfo.StandardOutputEncoding = $utf8
    $startInfo.StandardErrorEncoding = $utf8

    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    if (-not $process.Start()) {
        throw "Could not start MCP executable: $Executable"
    }
    $process | Add-Member -MemberType NoteProperty -Name McpErrorTask -Value $process.StandardError.ReadLineAsync()
    return $process
}

function Drain-McpDiagnostics {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    while ($Process.McpErrorTask.IsCompleted) {
        $line = $Process.McpErrorTask.Result
        if ($null -eq $line) {
            return
        }
        if (-not [string]::IsNullOrWhiteSpace($line)) {
            [Console]::WriteLine("[native] $line")
        }
        $Process.McpErrorTask = $Process.StandardError.ReadLineAsync()
    }
}

function Send-McpRequest {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][hashtable]$Request
    )

    $json = $Request | ConvertTo-Json -Compress -Depth 50
    $Process.StandardInput.WriteLine($json)
    $responseTask = $Process.StandardOutput.ReadLineAsync()
    while (-not $responseTask.IsCompleted) {
        Drain-McpDiagnostics $Process
        Start-Sleep -Milliseconds 25
    }
    Drain-McpDiagnostics $Process
    $line = $responseTask.Result
    if ([string]::IsNullOrWhiteSpace($line)) {
        throw "MCP process returned no response."
    }
    try {
        return $line | ConvertFrom-Json -DateKind String
    } catch {
        throw "MCP returned invalid JSON: $line"
    }
}

function Invoke-McpTool {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][int]$Id,
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][hashtable]$Arguments
    )

    $response = Send-McpRequest $Process @{
        jsonrpc = '2.0'
        id = $Id
        method = 'tools/call'
        params = @{ name = $Name; arguments = $Arguments }
    }
    if ($response.PSObject.Properties.Name -contains 'error' -and $null -ne $response.error) {
        throw "MCP tool '$Name' failed: $($response.error.message)"
    }
    if (($response.result.PSObject.Properties.Name -contains 'isError') -and $response.result.isError -eq $true) {
        $message = ($response.result.content | ForEach-Object { $_.text }) -join '; '
        throw "MCP tool '$Name' returned an error: $message"
    }
    if ($response.result.PSObject.Properties.Name -contains 'structuredContent' -and
        $null -ne $response.result.structuredContent) {
        $structured = $response.result.structuredContent
        if (($structured.PSObject.Properties.Name -contains 'results') -and
            ($structured.PSObject.Properties.Name -contains 'result_count')) {
            return @($structured.results)
        }
        return $structured
    }
    $text = @($response.result.content | Where-Object { $_.type -eq 'text' } | Select-Object -First 1).text
    if ([string]::IsNullOrWhiteSpace($text)) {
        return $response.result
    }
    try {
        return $text | ConvertFrom-Json -DateKind String
    } catch {
        return $text
    }
}

function Initialize-Mcp {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    $response = Send-McpRequest $Process @{
        jsonrpc = '2.0'
        id = 1
        method = 'initialize'
        params = @{}
    }
    if ($response.PSObject.Properties.Name -contains 'error' -and $null -ne $response.error) {
        throw "MCP initialize failed: $($response.error.message)"
    }
    return $response
}

function Stop-StreamfindMcp {
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    if (-not $Process.HasExited) {
        $Process.StandardInput.Close()
        if (-not $Process.WaitForExit(5000)) {
            $Process.Kill()
            $Process.WaitForExit()
        }
    }
    $Process.Dispose()
}

function Get-StreamfindDataRoot {
    param([Parameter(Mandatory = $true)][string]$RepositoryRoot)
    . (Join-Path $RepositoryRoot 'scripts/setup/example-data-common.ps1')
    return (Resolve-StreamfindExampleData -Ensure).DataRoot
}

function Get-StreamfindVendorRoot {
    if ($env:STREAMFIND_VENDOR_DATA_ROOT) {
        $root = (Resolve-Path $env:STREAMFIND_VENDOR_DATA_ROOT -ErrorAction Stop).Path
    } else {
        $root = 'E:\example_files\raw_vendor_files'
    }
    if (-not (Test-Path $root -PathType Container)) {
        throw "Vendor fixture root not found: $root"
    }
    return $root
}

function Get-BackendMcpExecutable {
    param(
        [Parameter(Mandatory = $true)][string]$RepositoryRoot
    )
    $name = if ($isWindowsPlatform) { 'streamfind-mcp.exe' } else { 'streamfind-mcp' }
    $buildDir = if ($isWindowsPlatform) { 'tmp/build/windows/core' } else { 'tmp/build/linux/core' }
    return (Join-Path (Join-Path $RepositoryRoot $buildDir) $name)
}
