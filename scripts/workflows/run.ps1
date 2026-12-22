[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('nta', 'impurities', 'quantification', 'opcua-ph', 'generic-nodes', 'vandeemter')]
    [string]$WorkflowName,
    [string]$ProjectName = '',
    [string]$PhServerDirectory = '',
    [string]$FixturePath = '',
    [string]$ServiceEndpoint = '',
    [switch]$WithoutInternalStandards,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $ServiceEndpoint) {
    $defaultPort = if (Test-Path -LiteralPath (Join-Path $repoRoot '.git') -PathType Leaf) { 8890 } else { 8787 }
    $ServiceEndpoint = "http://127.0.0.1:$defaultPort"
}
$endpointUri = [Uri]$ServiceEndpoint
if (-not $endpointUri.IsAbsoluteUri -or $endpointUri.Scheme -ne 'http' -or
    $endpointUri.Host -notin '127.0.0.1', 'localhost' -or $endpointUri.IsDefaultPort) {
    throw 'ServiceEndpoint must be an HTTP loopback endpoint with an explicit port.'
}
$endpoint = $ServiceEndpoint.TrimEnd('/')
$packageBin = Join-Path $repoRoot 'tmp/packaged_build/bin'
$cliName = if ($IsWindows) { 'streamfind.exe' } else { 'streamfind' }
$cli = Join-Path $packageBin $cliName
if (-not (Test-Path -LiteralPath $cli -PathType Leaf)) {
    throw "Packaged streamfind CLI not found: $cli. Build or refresh tmp/packaged_build first."
}
if ($WithoutInternalStandards -and $WorkflowName -ne 'quantification') {
    throw '-WithoutInternalStandards is only valid for quantification.'
}
if ($PhServerDirectory -and $WorkflowName -ne 'opcua-ph') {
    throw '-PhServerDirectory is only valid for opcua-ph.'
}
if ($FixturePath -and $WorkflowName -ne 'impurities') {
    throw '-FixturePath is only valid for impurities.'
}

function Invoke-PackagedCli {
    param([Parameter(Mandatory = $true)][string[]]$Arguments)
    & $cli @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Packaged CLI failed (exit $LASTEXITCODE): streamfind $($Arguments -join ' ')"
    }
}

function Test-PhServerListening {
    $client = [System.Net.Sockets.TcpClient]::new()
    try {
        $connection = $client.ConnectAsync('127.0.0.1', 4841)
        return $connection.Wait(500) -and $client.Connected
    } catch {
        return $false
    } finally {
        $client.Dispose()
    }
}

function Ensure-PhServer {
    if (Test-PhServerListening) {
        Write-Host 'Reusing the OPC UA server already listening on localhost:4841.'
        return
    }

    $serverRoot = if ($PhServerDirectory) {
        (Resolve-Path -LiteralPath $PhServerDirectory).Path
    } else {
        Join-Path $HOME 'Documents/GitHub/lads-server-collection'
    }
    $packageJsonPath = Join-Path $serverRoot 'package.json'
    if (-not (Test-Path -LiteralPath $packageJsonPath -PathType Leaf)) {
        throw "LADS server collection not found at '$serverRoot'. Pass --ph-server-path to its directory."
    }
    $packageJson = Get-Content -LiteralPath $packageJsonPath -Raw | ConvertFrom-Json
    if (-not $packageJson.scripts.'lads-ph-meter') {
        throw "The LADS server collection at '$serverRoot' has no lads-ph-meter npm script."
    }
    if (-not (Test-Path -LiteralPath (Join-Path $serverRoot 'node_modules') -PathType Container)) {
        throw "Dependencies are missing in '$serverRoot'. Install the collection dependencies before running this workflow."
    }

    $logRoot = Join-Path $repoRoot 'tmp/logs'
    New-Item -ItemType Directory -Force -Path $logRoot | Out-Null
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $stdoutPath = Join-Path $logRoot "opcua-ph-server-$stamp.out.log"
    $stderrPath = Join-Path $logRoot "opcua-ph-server-$stamp.err.log"
    $start = @{
        WorkingDirectory = $serverRoot
        RedirectStandardOutput = $stdoutPath
        RedirectStandardError = $stderrPath
        PassThru = $true
    }
    if ($IsWindows) {
        $commandProcessor = if ($env:ComSpec) { $env:ComSpec } else { 'cmd.exe' }
        $start.FilePath = $commandProcessor
        $start.ArgumentList = '/d /s /c "npm run lads-ph-meter"'
        $start.WindowStyle = 'Hidden'
    } else {
        $npm = Get-Command npm -CommandType Application -ErrorAction Stop | Select-Object -First 1
        $start.FilePath = $npm.Source
        $start.ArgumentList = @('run', 'lads-ph-meter')
    }
    $serverProcess = Start-Process @start
    Write-Host "Started the LADS pH meter server (PID $($serverProcess.Id)); waiting for localhost:4841."

    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 90) {
        if (Test-PhServerListening) {
            Write-Host "OPC UA server is listening on opc.tcp://localhost:4841. Logs: $stdoutPath and $stderrPath"
            return
        }
        $serverProcess.Refresh()
        if ($serverProcess.HasExited) {
            $stderr = if (Test-Path -LiteralPath $stderrPath) { (Get-Content -LiteralPath $stderrPath -Tail 20) -join "`n" } else { '' }
            $stdout = if (Test-Path -LiteralPath $stdoutPath) { (Get-Content -LiteralPath $stdoutPath -Tail 20) -join "`n" } else { '' }
            throw "The LADS pH meter server exited before opening port 4841. Logs: $stdoutPath and $stderrPath`n$stderr`n$stdout"
        }
        Start-Sleep -Milliseconds 500
    }
    throw "Timed out waiting for the LADS pH meter server on port 4841. It is still running as PID $($serverProcess.Id). Logs: $stdoutPath and $stderrPath"
}

$statusOutput = & $cli service status --json
if ($LASTEXITCODE -ne 0) { throw 'Could not query the packaged service status.' }
try {
    $services = @(ConvertFrom-Json -InputObject ($statusOutput -join "`n") -ErrorAction Stop)
} catch {
    throw "Packaged CLI returned invalid service status JSON: $($statusOutput -join ' ')"
}
$healthy = @($services | Where-Object { $_.health -eq 'healthy' })
$atDefaultEndpoint = @($healthy | Where-Object {
    $parsedEndpoint = $null
    [uri]::TryCreate([string]$_.endpoint, [UriKind]::Absolute, [ref]$parsedEndpoint) -and
        $parsedEndpoint.Port -eq $endpointUri.Port
})
if ($healthy.Count -gt 0 -and $atDefaultEndpoint.Count -eq 0) {
    $activeEndpoint = ($healthy | ForEach-Object endpoint) -join ', '
    throw "The packaged service is already running at $activeEndpoint. Select its endpoint with --url."
}
if ($atDefaultEndpoint.Count -eq 0) {
    $port = [string]$endpointUri.Port
    $listeners = [System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners()
    if ($listeners.Port -contains $endpointUri.Port) {
        throw "Port $port is already in use."
    }
    Write-Host "Starting packaged service on port ${port}: $packageBin"
    Invoke-PackagedCli -Arguments @('service', 'start', '--port', $port)
}

$defaultProject = switch ($WorkflowName) {
    nta { 'dev-nta-wastewater' }
    impurities { 'dev-impurities-acc1-27166' }
    'opcua-ph' { 'dev-opcua-ph-meter' }
    'generic-nodes' { 'dev-generic-nodes' }
    'vandeemter' { 'dev-vandeemter' }
    quantification {
        if ($WithoutInternalStandards) { 'dev-mrm-quantification-without-internal-standards' }
        else { 'dev-mrm-quantification-with-internal-standards' }
    }
}
if (-not $ProjectName) { $ProjectName = $defaultProject }
if ($ProjectName -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]*$') {
    throw 'Project name may contain only letters, numbers, dot, underscore, and hyphen.'
}
$projectRoot = Join-Path $repoRoot 'tmp/projects'
$projectPath = Join-Path $projectRoot "$ProjectName.sf"
if (Test-Path -LiteralPath $projectPath -PathType Leaf) {
    throw "Project path exists but is not a project directory: $projectPath"
}

if (-not (Test-Path -LiteralPath $projectPath -PathType Container) -or $Force) {
    $builderName = switch ($WorkflowName) {
        nta { 'nta.ps1' }
        impurities { 'impurities.ps1' }
        'opcua-ph' { 'opcua-ph.ps1' }
        'generic-nodes' { 'generic-nodes.ps1' }
        'vandeemter' { 'vandeemter.ps1' }
        quantification { 'quantification.ps1' }
    }
    $builder = Join-Path $PSScriptRoot $builderName
    $pwshName = if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' }
    $pwsh = Join-Path $PSHOME $pwshName
    $builderArguments = @('-NoProfile', '-File', $builder,
        '-ProjectName', $ProjectName, '-ServiceEndpoint', $endpoint)
    if ($WithoutInternalStandards) { $builderArguments += '-WithoutInternalStandards' }
    if ($FixturePath) { $builderArguments += '-FixtureRoot', $FixturePath }
    if ($Force) { $builderArguments += '-Force' }
    Write-Host "Creating demo project '$ProjectName' from workflow '$WorkflowName'."
    & $pwsh @builderArguments
    if ($LASTEXITCODE -ne 0) { throw "Could not create workflow project '$projectPath'." }
} else {
    Write-Host "Reusing existing workflow project: $projectPath"
    if ($WorkflowName -eq 'impurities' -and $FixturePath) {
        Write-Warning '--fixture-path is only used when creating a project. The existing project retains its saved input paths; use --force to rebuild it from the selected fixture directory.'
    }
}

if ($WorkflowName -eq 'opcua-ph') { Ensure-PhServer }

Write-Host "Running workflow project: $projectPath"
$deadline = [DateTime]::UtcNow.AddMinutes(15)
function Get-WorkflowExecution {
    $text = Invoke-PackagedCli -Arguments @('workflow', 'execution', 'get', '--project-path', $projectPath)
    return ($text -join "`n") | ConvertFrom-Json
}
function Get-ExecutionState($execution) {
    if ($execution.result) { return $execution.result.state }
    return $execution.state
}
try { $previous = Get-WorkflowExecution } catch { $previous = $null }
$previousLaunch = if ($previous) { $previous.progress.launch_id } else { '' }
try {
    $runOutput = Invoke-PackagedCli -Arguments @('workflow', 'run', '--project-path', $projectPath, '--execution-mode', 'detailed')
} catch {
    $startError = $_
    # A transport timeout can occur after admission. Check the persisted launch
    # before deciding whether the run actually failed to start.
    try { $admitted = Get-WorkflowExecution } catch { throw $startError }
    if (-not $admitted.progress.launch_id -or $admitted.progress.launch_id -eq $previousLaunch -or
        (Get-ExecutionState $admitted) -notin @('queued', 'running', 'cancelling', 'completed', 'failed', 'cancelled')) {
        throw $startError
    }
    Write-Warning 'The start response failed after workflow admission. Monitoring the admitted run.'
}
while ($true) {
    try {
        $execution = Get-WorkflowExecution
    } catch {
        if ([DateTime]::UtcNow -ge $deadline) { throw }
        Start-Sleep -Seconds 2
        continue
    }
    $state = Get-ExecutionState $execution
    if ($state -notin @('queued', 'running', 'cancelling')) { break }
    if ([DateTime]::UtcNow -ge $deadline) { throw 'Workflow execution timed out.' }
    Start-Sleep -Milliseconds 1000
}
if ($state -ne 'completed') {
    throw "Workflow ended in state '$state': $($execution | ConvertTo-Json -Depth 12 -Compress)"
}
if ($WorkflowName -eq 'generic-nodes') {
    $output = Join-Path $repoRoot "tmp/projects/$ProjectName-output.csv"
    if (-not (Test-Path -LiteralPath $output -PathType Leaf)) { throw "Missing output: $output" }
    $rows = @(Import-Csv -LiteralPath $output)
    if (($rows.sample -join ',') -ne 'A,B,C,D') { throw "Unexpected combined table: $output" }
}
Write-Host "Workflow completed at $endpoint. Project: $projectPath"
