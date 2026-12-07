#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$scriptRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$root = (Resolve-Path -LiteralPath (Join-Path $scriptRoot '..')).Path
$frontend = Join-Path $root 'frontend'
$platform = if ($IsWindows) { 'windows-core' } else { 'linux-core' }
$managedHome = $env:STREAMFIND_HOME ?? (Join-Path ([Environment]::GetFolderPath('UserProfile')) '.streamfind')
. (Join-Path $PSScriptRoot 'build/msys2-common.ps1')
. (Join-Path $PSScriptRoot 'setup/python-common.ps1')
. (Join-Path $PSScriptRoot 'setup/example-data-common.ps1')
$ucrt = if ($IsWindows) { Get-streamfindMSYS2Root $managedHome }
$msys2ManagedRoot = Join-Path $managedHome 'tools/msys2'
$bin = if ($IsWindows) { Join-Path $ucrt 'ucrt64/bin' }

function Resolve-Tool([string]$Name) {
    $commands = Get-Command $Name -CommandType Application -All -ErrorAction SilentlyContinue
    foreach ($command in $commands) {
        if ($IsLinux -and $command.Source -match '^/mnt/[a-z]/') { continue }
        return $command.Source
    }
    return $null
}

function New-Step([string]$Directory, [string]$Executable, [string[]]$Arguments) {
    if (!$Executable) { throw "Required executable is missing for: $($Arguments -join ' ')" }
    [ordered]@{ directory = $Directory; executable = $Executable; arguments = $Arguments }
}

function Get-DevelopmentScripts([string]$Directory, [string]$Prefix = '') {
    foreach ($item in Get-ChildItem -LiteralPath $Directory) {
        if ($item.Name.StartsWith('_') -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { continue }
        $id = "$Prefix$($item.Name)"
        if ($item.PSIsContainer) {
            Get-DevelopmentScripts $item.FullName "$id/"
        } elseif ($item.Extension -in '.ps1', '.py', '.sh', '.cmd', '.bat') {
            [pscustomobject]@{ id = $id; path = $item.FullName; extension = $item.Extension }
        }
    }
}

function Show-Help([string]$Topic) {
    $help = [ordered]@{
        'env show' = @('env show [--json]', 'Show the checkout, default build directory, and resolved tool paths.', 'Use --json for machine-readable output.')
        'env shell' = @('env shell [--dry-run]', 'Open PowerShell 7 with a checkout-local sfdev command.', 'Starts in the repository root. Type exit to return to the parent shell.')
        'doctor' = @('doctor [--workflow native|frontend|scripts] [--json]', 'Check tool availability and version commands for a workflow.', 'Without --workflow, checks all listed tools. Returns a nonzero exit code on failure.')
        'setup' = @('setup --components LIST [--dry-run]', 'Install native, java, frontend, browser, python, or data prerequisites.', 'The shared streamfind.data checkout is stored under .streamfind and downloaded on demand.')
        'configure' = @('configure [--config Debug|Release] [--dry-run]', 'Generate a native CMake build tree under the platform build directory.', "Defaults to $platform, Debug, and all plugins. CMake discovers all bundled plugins.", 'Example: sfdev configure --config Release')
        'build backend' = @('build backend [--target NAME] [--jobs N] [--dry-run]', 'Compile an existing native build with CMake.', "Configure first. Defaults to $platform and the default CMake target.", 'Example: sfdev build backend --target streamfind_statistics_unit')
        'build frontend' = @('build frontend [--dry-run]', 'Run npm run build in frontend/ and write assets to frontend/dist/.', 'Run sfdev setup --components frontend when Node.js/npm are missing or frontend dependencies are not installed.')
        'build all' = @('build all [--jobs N] [--dry-run]', 'Build the configured native build, then build frontend assets.', "Defaults to $platform. Requires both native configuration and frontend dependencies.")
        'test backend' = @('test backend [--list] [--filter REGEX] [--label REGEX] [--jobs N] [--dry-run]', 'List or run CTest tests in a native build.', "Defaults to $platform. Build the selected tests first. Use --list to inspect tests without running them.", "Example: sfdev test backend --filter '^streamfind_statistics_unit$'")
        'test frontend' = @('test frontend [--watch] [--dry-run] [-- ARGUMENTS]', 'Run Vitest once, or keep it running with --watch.', 'Requires frontend dependencies. Run sfdev setup --components frontend first when needed.')
        'test browser' = @('test browser [--url URL] [--dry-run]', 'Run the Playwright smoke check against the packaged app.', 'Build or refresh tmp/packaged_build first. Defaults to http://127.0.0.1:8787. Install frontend dependencies and Playwright Chromium first.')
        'check frontend' = @('check frontend [--dry-run]', 'Run the frontend build, lint, and formatting check in order.', 'Requires installed frontend dependencies. Stops at the first failed step.')
        'package' = @('package [--frontend-only] [--dry-run]', 'Build or refresh the unpacked Windows app used for development verification under tmp/packaged_build/.', 'Run on the Windows development machine, never through WSL. The full workflow builds frontend and native targets, runs CTest, and stages the package. Use --frontend-only after UI changes to rebuild assets and update an existing package.')
        'clean' = @('clean --scope build|after-tests|all-temp [--dry-run]', 'Remove the platform build tree, disposable test output, or all repository tmp/ contents.', 'after-tests removes generated projects, logs, and scratch while keeping tmp/build/, tmp/packaged_build/, and tmp/release-output/. Use --dry-run to preview deletions. all-temp also removes those preserved build and release artifacts.')
        'script list' = @('script list [--json]', 'List development scripts under scripts/dev/ and show interpreter availability.', 'Build, setup, workflow, release, and packaged-test helpers have dedicated command folders and are not listed here.')
        'script info' = @('script info PATH', 'Show the interpreter, working directory, and invocation for a script.', 'Use a path from script list. Example: sfdev script info cpp/test-data.ps1')
        'script run' = @('script run PATH [--dry-run] [-- ARGUMENTS]', 'Run a development script from the checkout root and log to tmp/logs/.', 'Pass the script arguments after --. Python scripts use the repository .venv.', 'Example: sfdev script run cpp/test-data.ps1')
        'workflows' = @('workflows nta|impurities|quantification|opcua-ph [--without-internal-standards] [--project-name NAME] [--url ENDPOINT] [--fixture-path PATH] [--force] [--dry-run]', 'Create a validated, editable workflow project through MCP in a running service.', 'Creates a .sf folder under tmp/projects/ and does not execute operations. NTA and MRM quantification use the configured shared streamfind.data checkout. Quantification includes internal-standard normalization by default; pass --without-internal-standards for direct analyte-response quantification. opcua-ph targets the local LADS pH meter server at opc.tcp://localhost:4841. --url selects the streamfind service endpoint. For impurities, --fixture-path selects the ACC1_27166_4 fixture directory; STREAMFIND_IMPURITIES_FIXTURE_ROOT can set a per-machine default. --force replaces the named project; close it in the app first.')
        'workflows run' = @('workflows run nta|impurities|quantification|opcua-ph [--without-internal-standards] [--project-name NAME] [--ph-server-path PATH] [--fixture-path PATH] [--force] [--dry-run]', 'Run a saved demo project through the packaged service.', 'Uses tmp/packaged_build/bin/streamfind(.exe), starts or reuses its tray-managed service on port 8787, and ensures the tray manager is open. Creates the named project if missing; an existing project is reused as-is unless --force replaces it from the current demo. For opcua-ph, starts the pH server from the LADS server collection when localhost:4841 is not already listening; --ph-server-path overrides the collection directory. For impurities, --fixture-path overrides STREAMFIND_IMPURITIES_FIXTURE_ROOT when creating the project. Runs through the packaged CLI so the project remains available for app inspection.')
        'version show' = @('version show', 'Print the canonical streamfind version from VERSION.')
        'version bump' = @('version bump patch|minor|major [--dry-run]', 'Advance the canonical VERSION.', 'Resets lower components and prints the previous and next version.')
        'plugin list' = @('plugin list', 'List the bundled native plugin directories.')
        'plugin new' = @('plugin new PATH [--kind backend|frontend|viewer|full] [--plugin ID] [--dry-run]', 'Create an external backend, frontend module, standalone React viewer, or combined plugin project.')
        'plugin build' = @('plugin build PATH --sdk PATH [--dry-run]', 'Configure and compile an external native plugin against the SDK in a matching runtime archive.')
        'plugin test' = @('plugin test PATH [--dry-run]', 'Run the external native plugin CTest suite.')
        'plugin stage' = @('plugin stage PATH [--dry-run]', 'Install a built external native plugin under tmp/build/.../stage/plugins/custom/custom.plugin.<name>/.')
        'plugin validate' = @('plugin validate PATH --sdk PATH [--dry-run]', 'Validate the staged native plugin with the validator from a matching runtime archive.')
        'release prepare' = @('release prepare [--linux] [--distribution NAME] [--dry-run]', 'Build and validate a runtime release archive.', 'Without --linux, uses the current host. On Windows, --linux mirrors the checkout into the WSL user home under the worktree name, builds and tests there, then exports the archive back to tmp/release-output/. Requires a clean committed checkout.')
        'release verify' = @('release verify [--linux] [--distribution NAME] [--dry-run]', 'Verify checksums and smoke-test an extracted runtime archive.', 'Without --linux, verifies the current host release. On Windows, --linux runs the extracted Linux package checks inside the native WSL worktree mirror.')
        'release publish' = @('release publish [--dry-run]', 'Publish checksum-verified runtime archives to GitHub.', 'Requires authenticated gh and an existing remote version tag.')
    }
    if (!$Topic) {
        'sfdev developer CLI'
        'Run sfdev help <command> for details. Example: sfdev help script run'
        ''
        foreach ($entry in $help.GetEnumerator()) {
            "  $($entry.Key.PadRight(17)) $($entry.Value[1])"
        }
        return
    }
    $matches = @($help.Keys | Where-Object { $_ -eq $Topic -or $_.StartsWith("$Topic ", [StringComparison]::OrdinalIgnoreCase) })
    if (!$matches) { throw "Unknown help topic: $Topic. Run sfdev help." }
    foreach ($key in $matches) {
        $usage, $summary, $details = $help[$key]
        "Usage: sfdev $usage"
        $summary
        $details
        ''
    }
}

try {
    if ($args.Count -eq 0 -or $args[0] -in 'help', '--help') {
        Show-Help (($args | Select-Object -Skip 1) -join ' ')
        exit 0
    }
    $command = $args[0]
    $subject = ''
    $index = 1
    if ($command -in 'env', 'build', 'test', 'check', 'version', 'script', 'release', 'plugin', 'workflows') {
        if ($args.Count -lt 2) { throw "Missing subcommand for $command" }
        $subject = $args[1]
        $index = 2
    }
    $workflowRunName = ''
    if ($command -eq 'workflows' -and $subject -eq 'run') {
        if ($args.Count -lt 3 -or $args[2].StartsWith('--')) { throw 'Choose a workflow to run: nta, impurities, quantification, or opcua-ph.' }
        $workflowRunName = $args[2]
        $index = 3
    }
    $scriptId = ''
    $pluginPath = ''
    if ($command -eq 'plugin' -and $subject -in 'new', 'build', 'test', 'stage', 'validate') {
        if ($args.Count -lt 3 -or $args[2].StartsWith('--')) { throw 'Specify an external plugin path' }
        $pluginPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($args[2])
        $index = 3
    }
    $bump = ''
    if ("$command/$subject" -eq 'version/bump') {
        if ($args.Count -lt 3 -or $args[2] -notin 'patch', 'minor', 'major') { throw 'Choose patch, minor, or major' }
        $bump = $args[2]
        $index = 3
    }
    if ("$command/$subject" -in 'script/info', 'script/run') {
        if ($args.Count -lt 3) { throw 'Specify a script path from sfdev script list' }
        $scriptId = $args[2].Replace('\', '/')
        $index = 3
    }
    $allowed = switch ("$command/$subject") {
        'env/show' { 'json' }
        'env/shell' { 'dry-run' }
        'script/list' { 'json' }
        'script/info' { }
        'script/run' { 'dry-run' }
        'workflows/nta' { 'project-name', 'url', 'force', 'dry-run' }
        'workflows/impurities' { 'project-name', 'url', 'fixture-path', 'force', 'dry-run' }
        'workflows/quantification' { 'project-name', 'url', 'force', 'dry-run', 'without-internal-standards' }
        'workflows/opcua-ph' { 'project-name', 'url', 'force', 'dry-run' }
        'workflows/run' { 'project-name', 'force', 'dry-run', 'without-internal-standards', 'ph-server-path', 'fixture-path' }
        'doctor/' { 'json', 'workflow' }
        'setup/' { 'components', 'dry-run' }
        'plugin/list' { }
        'plugin/new' { 'kind', 'plugin', 'dry-run' }
        'plugin/build' { 'sdk', 'dry-run' }
        'plugin/test' { 'dry-run' }
        'plugin/stage' { 'dry-run' }
        'plugin/validate' { 'sdk', 'dry-run' }
        'release/prepare' { 'linux', 'distribution', 'dry-run' }
        'release/verify' { 'linux', 'distribution', 'dry-run' }
        'release/publish' { 'dry-run' }
        'configure/' { 'config', 'dry-run' }
        'build/backend' { 'target', 'jobs', 'dry-run' }
        'build/frontend' { 'dry-run' }
        'build/all' { 'jobs', 'dry-run' }
        'test/backend' { 'list', 'filter', 'label', 'jobs', 'dry-run' }
        'test/frontend' { 'watch', 'dry-run' }
        'test/browser' { 'url', 'dry-run' }
        'clean/' { 'scope', 'dry-run' }
        'check/frontend' { 'dry-run' }
        'package/' { 'frontend-only', 'dry-run' }
        'version/show' { }
        'version/bump' { 'dry-run' }
        default { throw "Unknown command: $command $subject" }
    }
    $logExecution = $command -in 'configure', 'build', 'test', 'check', 'package', 'setup', 'release' -or
        ($command -eq 'plugin' -and $subject -ne 'list') -or
        "$command/$subject" -eq 'script/run'
    if ($command -eq 'workflows') { $logExecution = $true }
    if ($logExecution) { $allowed = @($allowed) + 'json' }
    $options = @{}
    $forward = @()
    for (; $index -lt $args.Count; $index++) {
        $argument = $args[$index]
        if ($argument -eq '--' -and "$command/$subject" -in 'test/frontend', 'script/run') {
            $forward = @($args | Select-Object -Skip ($index + 1))
            break
        }
        $name = $argument -replace '^--', ''
        if (!$argument.StartsWith('--') -or $name -notin $allowed -or $options.ContainsKey($name)) {
            throw "Unexpected option: $argument"
        }
        if ($name -in 'json', 'list', 'watch', 'dry-run', 'frontend-only', 'force', 'linux', 'without-internal-standards') { $options[$name] = $true; continue }
        if (++$index -ge $args.Count -or ([string]$args[$index]).StartsWith('--')) { throw "Missing value for --$name" }
        $options[$name] = $args[$index]
    }
    $buildPlatform = if ($IsWindows) { 'windows/core' } else { 'linux/core' }
    $tree = Join-Path $root "tmp/build/$buildPlatform"
    $npmName = if ($IsWindows) { 'npm.cmd' } else { 'npm' }
    $pwsh = Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })
    $nodeVersion = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'setup/node-version.txt') -Raw).Trim()
    $managedNodeDir = Join-Path $managedHome "tools/node/v$nodeVersion/$(if ($IsWindows) { 'windows-x64' } else { 'linux-x64' })"
    $managedNodeBin = Join-Path $managedNodeDir 'bin'
    if ($IsWindows) { $managedNodeBin = $managedNodeDir }
    $nodeManaged = Join-Path $managedNodeBin $(if ($IsWindows) { 'node.exe' } else { 'node' })
    $npmManaged = Join-Path $managedNodeBin $npmName
    $selectedNode = if ((Test-Path -LiteralPath $nodeManaged -PathType Leaf) -and
        (Test-Path -LiteralPath $npmManaged -PathType Leaf)) { $nodeManaged } else { $null }
    $selectedNpm = if ($selectedNode) { $npmManaged } else { $null }
    $tools = [ordered]@{
        pwsh = $pwsh
        git = Resolve-Tool git
        cmake = if ($IsWindows) { Join-Path $bin 'cmake.exe' } else { Resolve-Tool cmake }
        ctest = if ($IsWindows) { Join-Path $bin 'ctest.exe' } else { Resolve-Tool ctest }
        npm = $selectedNpm
        node = $selectedNode
        gcc = if ($IsWindows) { Join-Path $bin 'gcc.exe' } else { Resolve-Tool gcc }
        gxx = if ($IsWindows) { Join-Path $bin 'g++.exe' } else { Resolve-Tool 'g++' }
        ninja = if ($IsWindows) { Join-Path $bin 'ninja.exe' } else { Resolve-Tool ninja }
        python = Join-Path $root $(if ($IsWindows) { '.venv/Scripts/python.exe' } else { '.venv/bin/python' })
    }
    $basePython = Get-streamfindManagedPython -ManagedHome $managedHome
    $environment = [ordered]@{}
    if ($IsWindows) {
        $environment.STREAMFIND_MSYS2_ROOT = $ucrt
        $environment.MSYSTEM = 'UCRT64'
        $environment.PATH = "$bin;$env:PATH"
    } elseif ($IsLinux) {
        $environment.PATH = ($env:PATH.Split(':') | Where-Object { $_ -and $_ -notmatch '^/mnt/[a-z]/' }) -join ':'
    }
    if ($tools.node -eq $nodeManaged) {
        $environment.PATH = if ($IsWindows) { "$managedNodeBin;$($environment.PATH ?? $env:PATH)" }
            else { "$managedNodeBin`:$($environment.PATH ?? $env:PATH)" }
    }

    if ("$command/$subject" -in 'env/show', 'doctor/') {
        $workflow = $options.workflow ?? 'all'
        $required = switch ($workflow) {
            all { $tools.Keys }
            native { 'pwsh', 'cmake', 'ctest', 'gcc', 'gxx', 'ninja' }
            frontend { 'pwsh', 'node', 'npm' }
            scripts { 'pwsh', 'python' }
            default { throw "Unknown workflow: $workflow" }
        }
        $inventory = foreach ($entry in $tools.GetEnumerator()) {
            if ($entry.Key -notin $required) { continue }
            $available = [bool]($entry.Value -and (Test-Path -LiteralPath $entry.Value -PathType Leaf))
            $source = switch ($entry.Key) {
                pwsh { 'current PowerShell installation' }
                python { 'repository .venv' }
                { $IsWindows -and $_ -in 'cmake', 'ctest', 'gcc', 'gxx', 'ninja' } {
                    if ($ucrt.StartsWith($msys2ManagedRoot, [StringComparison]::OrdinalIgnoreCase)) { 'managed .streamfind tools' }
                    elseif ($env:STREAMFIND_MSYS2_ROOT) { 'STREAMFIND_MSYS2_ROOT' }
                    elseif ($ucrt -ieq 'C:\msys64') { 'system MSYS2 installation' }
                    else { 'MSYS2 UCRT64 found on PATH' }
                }
                { $_ -in 'node', 'npm' } {
                    'managed .streamfind tools'
                }
                default { 'PATH' }
            }
            $version = $null
            $diagnostic = $null
            if ($available) {
                try {
                    $versionLines = & $entry.Value --version 2>&1
                    if ($LASTEXITCODE -ne 0) { throw "Version command exited with code $LASTEXITCODE" }
                    $version = [string]($versionLines | Select-Object -First 1)
                    if (!$version) { throw 'Version command returned no output' }
                } catch { $diagnostic = $_.Exception.Message }
            } else {
                $diagnostic = switch ($entry.Key) {
                    python {
                        if ($basePython) { "Run sfdev setup --components python to create the repository .venv with managed Python $($basePython.Version)." }
                        else { 'Run sfdev setup --components python to install the pinned Python under .streamfind/tools and create the repository .venv.' }
                    }
                    { $IsWindows -and $_ -in 'cmake', 'ctest', 'gcc', 'gxx', 'ninja' } { 'Run sfdev setup --components native. Missing MSYS2 and UCRT64 packages are installed under .streamfind/tools.' }
                    { $_ -in 'node', 'npm' } {
                        'Run sfdev setup --components frontend to install the pinned Node.js/npm bundle under .streamfind/tools.'
                    }
                    default { "Install $($entry.Key) and make it available on PATH." }
                }
            }
            [ordered]@{ name = $entry.Key; path = $entry.Value; source = $source; available = $available
                version = $version; diagnostic = $diagnostic }
        }
        $exampleData = Resolve-StreamfindExampleData
        $dataRoot = $exampleData.RepositoryRoot
        $impuritiesFixtureRoot = $env:STREAMFIND_IMPURITIES_FIXTURE_ROOT
        $impuritiesFixtureAvailable = [bool]($impuritiesFixtureRoot -and
            (Test-Path -LiteralPath $impuritiesFixtureRoot -PathType Container))
        $issues = @()
        if (!(Test-Path -LiteralPath $exampleData.DataRoot -PathType Container)) {
            $issues += "Shared example data is not installed. Run 'sfdev setup --components data' before data-backed builds or tests."
        }
        if ($workflow -in 'all', 'native') {
            $cmakeVersion = ($inventory | Where-Object name -eq cmake).version
            if ($cmakeVersion -match '(\d+\.\d+\.\d+)' -and [version]$Matches[1] -lt [version]'3.25') {
                $issues += 'CMake 3.25 or later is required for the repository presets.'
            }
            if ($tools.gcc -and $tools.gxx -and (Test-Path $tools.gcc) -and (Test-Path $tools.gxx)) {
                $cTarget = & $tools.gcc -dumpmachine
                $cxxTarget = & $tools.gxx -dumpmachine
                $cVersion = & $tools.gcc -dumpfullversion
                $cxxVersion = & $tools.gxx -dumpfullversion
                if (!$cTarget -or !$cVersion -or $cTarget -ne $cxxTarget -or $cVersion -ne $cxxVersion) {
                    $issues += 'GCC and G++ must report matching targets and versions.'
                }
                $arrow = if ($IsWindows) { Join-Path $ucrt 'ucrt64/lib/cmake/Arrow/ArrowConfig.cmake' }
                    else { "/usr/lib/$cxxTarget/cmake/Arrow/ArrowConfig.cmake" }
                if (!(Test-Path -LiteralPath $arrow)) { $issues += "Arrow CMake package missing at $arrow. Run sfdev setup --components native." }
            }
            $javaName = if ($IsWindows) { 'java.exe' } else { 'java' }
            $javaReady = $false
            foreach ($jdk in Get-ChildItem -LiteralPath (Join-Path $managedHome 'tools/java') -Directory -Filter 'jdk-21.*' -ErrorAction SilentlyContinue) {
                $java = Join-Path $jdk.FullName "bin/$javaName"
                if (!(Test-Path -LiteralPath $java -PathType Leaf)) { continue }
                $javaVersion = & $java -version 2>&1
                if ($LASTEXITCODE -eq 0 -and ($javaVersion -join "`n") -match 'version "21(?:[."]|$)') { $javaReady = $true; break }
            }
            if (!$javaReady) { $issues += 'Managed Java 21 is unavailable. Run sfdev setup --components java.' }
        }
        $report = [ordered]@{ checkout = $root; build_directory = $tree; workflow = $workflow
            managed_home = $managedHome; default_data_root = $dataRoot
            impurities_fixture_root = $impuritiesFixtureRoot
            impurities_fixture_available = $impuritiesFixtureAvailable
            default_data_available = (Test-Path -LiteralPath $exampleData.DataRoot -PathType Container)
            tools = @($inventory); issues = $issues }
        if ($options.json) { $report | ConvertTo-Json -Depth 5 }
        else {
            $fixtureSummary = if ($impuritiesFixtureRoot) {
                "$impuritiesFixtureRoot (available: $impuritiesFixtureAvailable)"
            } else { 'not configured; pass --fixture-path for a command' }
            "Checkout: $root"
            "Build directory: $tree"
            "Managed home: $managedHome"
            "Default data root: $dataRoot (available: $($report.default_data_available))"
            "Impurities fixture root: $fixtureSummary"
            foreach ($tool in $inventory) {
                "$($tool.name): $($tool.version ?? 'unavailable') [$($tool.source)] $($tool.path)"
                if ($tool.diagnostic) { "  $($tool.diagnostic)" }
            }
            foreach ($issue in $issues) { "  $issue" }
        }
        if ($command -eq 'doctor' -and ($issues -or ($inventory | Where-Object { $_.diagnostic }))) { exit 1 }
        exit 0
    }
    if ($command -eq 'version') {
        $versionFile = Join-Path $root 'VERSION'
        $current = (Get-Content -LiteralPath $versionFile -Raw).Trim()
        if ($subject -eq 'show') { $current; exit 0 }
        if ($current -notmatch '^\d+\.\d+\.\d+$') { throw "Unsupported VERSION: $current" }
        $parsed = [version]$current
        $next = switch ($bump) {
            major { "$($parsed.Major + 1).0.0" }
            minor { "$($parsed.Major).$($parsed.Minor + 1).0" }
            patch { "$($parsed.Major).$($parsed.Minor).$($parsed.Build + 1)" }
        }
        if (!$options['dry-run']) { [IO.File]::WriteAllText($versionFile, "$next`n") }
        "$current -> $next"
        exit 0
    }
    if ($command -eq 'clean') {
        $cleanScript = Join-Path $PSScriptRoot 'clean/clean.ps1'
        if (-not (Test-Path -LiteralPath $cleanScript -PathType Leaf)) { throw "Clean implementation is missing: $cleanScript" }
        $cleanArguments = @('-NoProfile', '-File', $cleanScript, '-RepositoryRoot', $root, '-Scope', $options.scope)
        if ($options['dry-run']) { $cleanArguments += '-DryRun' }
        & $pwsh @cleanArguments
        if ($LASTEXITCODE -ne 0) { throw "Clean command failed (exit $LASTEXITCODE)." }
        exit 0
    }
    $jobs = $options.jobs
    if ($jobs -and $jobs -notmatch '^[1-9][0-9]*$') { throw '--jobs must be a positive integer' }
    $steps = @()
    $releaseCommit = $null
    if ($command -eq 'plugin') {
        if ($subject -eq 'list') {
            Get-ChildItem -LiteralPath (Join-Path $root 'cpp/plugins') -Directory |
                Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'CMakeLists.txt') } |
                Sort-Object Name | Select-Object -ExpandProperty Name
            exit 0
        }
        if ($subject -eq 'new') {
            $arguments = @((Join-Path $PSScriptRoot 'plugin/new/plugin_generator.py'), 'init', $pluginPath)
            if ($options.kind) { $arguments += '--kind', $options.kind }
            if ($options.plugin) { $arguments += '--plugin', $options.plugin }
            $steps += New-Step $root $tools.python $arguments
        } else {
            $source = Join-Path $pluginPath 'backend'
            if (!(Test-Path -LiteralPath (Join-Path $source 'CMakeLists.txt'))) { $source = $pluginPath }
            if (!(Test-Path -LiteralPath (Join-Path $source 'CMakeLists.txt'))) { throw "Native plugin CMakeLists.txt missing: $source" }
            $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($source))).Substring(0, 16)
            $pluginTree = Join-Path $root "tmp/build/external-plugins/$key"
            $stage = Join-Path $pluginTree 'stage'
            if ($subject -in 'build', 'validate') {
                if (!$options.sdk) { throw 'Specify the matching runtime archive with --sdk PATH' }
                $kit = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($options.sdk)
                $kitConfig = Join-Path $kit 'sdk/native/cmake/streamfind'
                if (!(Test-Path -LiteralPath (Join-Path $kitConfig 'streamfindConfig.cmake'))) { throw "Runtime archive SDK CMake package missing: $kitConfig" }
                $activePath = $environment.PATH ?? $env:PATH
                $environment.PATH = (Join-Path $kit 'bin') + [IO.Path]::PathSeparator + $activePath
            }
            switch ($subject) {
                build {
                    $steps += New-Step $root $tools.cmake @('-G', 'Ninja', '-S', $source, '-B', $pluginTree,
                        "-Dstreamfind_DIR=$kitConfig", "-DCMAKE_CXX_COMPILER=$($tools.gxx)",
                        "-DCMAKE_MAKE_PROGRAM=$($tools.ninja)", '-DCMAKE_BUILD_TYPE=Release')
                    $steps += New-Step $root $tools.cmake @('--build', $pluginTree)
                }
                test { $steps += New-Step $root $tools.ctest @('--test-dir', $pluginTree, '--output-on-failure', '--no-tests=error') }
                stage {
                    $step = New-Step $root $tools.cmake @('--install', $pluginTree, '--prefix', $stage)
                    $step['output'] = $stage
                    $steps += $step
                }
                validate {
                    $manifestFile = Join-Path $pluginTree 'plugin.json'
                    $manifest = Get-Content -LiteralPath $manifestFile -Raw | ConvertFrom-Json
                    $platformKey = if ($IsWindows) { 'windows-x86_64' } else { 'linux-x86_64' }
                    if ($manifest.plugin -notmatch '^[a-z][a-z0-9_]*$') { throw 'Invalid manifest plugin' }
                    $validator = Join-Path $kit $(if ($IsWindows) { 'sdk/native/bin/streamfind_sdk_plugin_validator.exe' } else { 'sdk/native/bin/streamfind_sdk_plugin_validator' })
                    $pluginId = "custom.plugin.$($manifest.plugin)"
                    $steps += New-Step $root $validator @('--source-dir', $source,
                        '--output-dir', (Join-Path $stage "plugins/custom/$pluginId"),
                        '--manifest', $manifestFile, '--plugin', $manifest.plugin, '--library', $manifest.library.$platformKey)
                }
            }
        }
    }
    if ($command -eq 'setup') {
        $components = @($options.components -split ',')
        if (!$options.components -or ($components | Where-Object { $_ -notin 'native', 'java', 'frontend', 'browser', 'python', 'data' })) {
            throw 'Choose components from native, java, frontend, browser, python, data'
        }
        if ('data' -in $components) {
            $steps += New-Step $root $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'setup/setup-example-data.ps1'))
        }
        if ('python' -in $components) {
            $steps += New-Step $root $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'setup/setup-python.ps1'))
        }
        if ('native' -in $components) {
            $provisioner = Join-Path $PSScriptRoot 'release/dev/streamfind-dev-setup.ps1'
            if ($IsWindows) {
                $steps += New-Step $root $pwsh @('-NoProfile', '-File', $provisioner,
                    '-Command', 'setup', '-Target', 'native', '-Workspace', $root)
            } elseif ($IsLinux) {
                $steps += New-Step $root $pwsh @('-NoProfile', '-File', $provisioner,
                    '-Command', 'setup', '-Target', 'native', '-Workspace', $root)
            } else { throw 'Native package setup supports Windows MSYS2 UCRT64 and Ubuntu/Debian APT.' }
        }
        if ('native' -in $components -or 'java' -in $components) {
            $steps += New-Step $root $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'setup/setup-java.ps1'))
        }
        if (('frontend' -in $components -or 'browser' -in $components) -and !$tools.node) {
            $provisioner = Join-Path $PSScriptRoot 'release/dev/streamfind-dev-setup.ps1'
            $provisionerArguments = @('-NoProfile', '-File', $provisioner,
                '-Command', 'setup', '-Target', 'viewer', '-Workspace', $root)
            if ('frontend' -in $components) { $provisionerArguments += @('-Viewer', $frontend) }
            $steps += New-Step $root $pwsh $provisionerArguments
            $tools.node = $nodeManaged
            $tools.npm = $npmManaged
            $environment.PATH = if ($IsWindows) { "$managedNodeBin;$($environment.PATH ?? $env:PATH)" }
                else { "$managedNodeBin`:$($environment.PATH ?? $env:PATH)" }
        }
        if ('frontend' -in $components) {
            $steps += New-Step $frontend $tools.npm @('ci', '--engine-strict')
        }
        if ('browser' -in $components) {
            $environment.PLAYWRIGHT_BROWSERS_PATH = Join-Path $managedHome 'tools/playwright'
            $playwright = Join-Path $frontend 'node_modules/playwright/cli.js'
            if ('frontend' -notin $components -and !$options['dry-run'] -and !(Test-Path -LiteralPath $playwright)) {
                throw 'Install frontend dependencies first with sfdev setup --components frontend'
            }
            $steps += New-Step $frontend $tools.node @($playwright, 'install', 'chromium')
        }
    }
    if ("$command/$subject" -eq 'test/browser') {
        if (!$options.url) { $options.url = 'http://127.0.0.1:8787/' }
        $endpoint = $null
        if (![uri]::TryCreate($options.url, [UriKind]::Absolute, [ref]$endpoint) -or $endpoint.Scheme -notin 'http', 'https') {
            throw 'Specify an HTTP or HTTPS frontend URL with --url'
        }
        $environment.STREAMFIND_FRONTEND_URL = $endpoint.AbsoluteUri
        $environment.PLAYWRIGHT_BROWSERS_PATH = Join-Path $managedHome 'tools/playwright'
        $steps += New-Step $frontend $tools.npm @('run', 'browser:smoke')
    }
    if ($command -eq 'workflows') {
        if ($subject -eq 'run') {
            if ($workflowRunName -notin 'nta', 'impurities', 'quantification', 'opcua-ph') {
                throw 'Choose a workflow to run: nta, impurities, quantification, or opcua-ph.'
            }
            if ($options['without-internal-standards'] -and $workflowRunName -ne 'quantification') {
                throw '--without-internal-standards is only valid when running quantification.'
            }
            if ($options['ph-server-path'] -and $workflowRunName -ne 'opcua-ph') {
                throw '--ph-server-path is only valid when running opcua-ph.'
            }
            if ($options['fixture-path'] -and $workflowRunName -ne 'impurities') {
                throw '--fixture-path is only valid when running impurities.'
            }
            $runScript = Join-Path $PSScriptRoot 'workflows/run.ps1'
            if (-not (Test-Path -LiteralPath $runScript -PathType Leaf)) { throw "Workflow runner is missing: $runScript" }
            $workflowArguments = @('-NoProfile', '-File', $runScript, '-WorkflowName', $workflowRunName)
            if ($options['project-name']) { $workflowArguments += '-ProjectName', $options['project-name'] }
            if ($options['without-internal-standards']) { $workflowArguments += '-WithoutInternalStandards' }
            if ($options['ph-server-path']) { $workflowArguments += '-PhServerDirectory', $options['ph-server-path'] }
            if ($options['fixture-path']) { $workflowArguments += '-FixturePath', $options['fixture-path'] }
        } else {
            $workflowScripts = @{
                nta = 'nta.ps1'
                impurities = 'impurities.ps1'
                quantification = 'quantification.ps1'
                'opcua-ph' = 'opcua-ph.ps1'
            }
            if (-not $workflowScripts.ContainsKey($subject)) {
                throw 'Choose a workflow template: nta, impurities, quantification, or opcua-ph.'
            }
            if ($options['without-internal-standards'] -and $subject -ne 'quantification') {
                throw '--without-internal-standards is only valid for workflows quantification.'
            }
            if ($options['fixture-path'] -and $subject -ne 'impurities') {
                throw '--fixture-path is only valid for workflows impurities.'
            }
            $workflowScript = Join-Path $PSScriptRoot "workflows/$($workflowScripts[$subject])"
            if (-not (Test-Path -LiteralPath $workflowScript -PathType Leaf)) { throw "Workflow helper is missing: $workflowScript" }
            $workflowArguments = @('-NoProfile', '-File', $workflowScript)
            if ($options['project-name']) { $workflowArguments += '-ProjectName', $options['project-name'] }
            if ($options.url) { $workflowArguments += '-ServiceEndpoint', $options.url }
            if ($options['without-internal-standards']) { $workflowArguments += '-WithoutInternalStandards' }
            if ($options['fixture-path']) { $workflowArguments += '-FixtureRoot', $options['fixture-path'] }
        }
        if ($options.force) { $workflowArguments += '-Force' }
        $steps += New-Step $root $pwsh $workflowArguments
    }
    if ($command -eq 'release' -and $subject -eq 'verify' -and $options.linux -and $IsWindows) {
        $version = (Get-Content -LiteralPath (Join-Path $root 'VERSION') -Raw).Trim()
        $linuxHelper = Join-Path $PSScriptRoot 'release/cpp/release-cpp-wsl.ps1'
        $linuxArguments = @('-NoProfile', '-File', $linuxHelper, '-Command', 'verify', '-Version', $version)
        if ($options.distribution) { $linuxArguments += '-Distribution', $options.distribution }
        $steps += New-Step $root $pwsh $linuxArguments
    } elseif ($command -eq 'release' -and $subject -in 'verify', 'publish') {
        if ($options.linux) { throw '--linux is supported for release prepare and release verify on Windows, not release publish' }
        $version = (Get-Content -LiteralPath (Join-Path $root 'VERSION') -Raw).Trim()
        $arguments = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'release/publish-release.ps1'), '-Version', $version)
        if ($subject -eq 'verify') { $arguments += '-VerifyOnly' }
        else { $arguments += '-RequireProvenance' }
        $steps += New-Step $root $pwsh $arguments
    }
    if ("$command/$subject" -eq 'release/prepare') {
        $version = (Get-Content -LiteralPath (Join-Path $root 'VERSION') -Raw).Trim()
        if ($command -eq 'release' -and !$options['dry-run']) {
            $git = Resolve-Tool git
            if (!$git) { throw 'Git is required for release preparation' }
            $changes = & $git -C $root status --porcelain
            if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Release preparation requires a clean committed checkout' }
            $releaseCommit = & $git -C $root rev-parse HEAD
            if ($LASTEXITCODE -ne 0 -or $releaseCommit -notmatch '^[0-9a-f]{40}$') { throw 'Cannot resolve the release source commit' }
        }
        $scriptDirectory = Join-Path $PSScriptRoot 'release/cpp'
        if ($IsWindows -and $options.linux) {
            $linuxHelper = Join-Path $PSScriptRoot 'release/cpp/release-cpp-wsl.ps1'
            $linuxArguments = @('-NoProfile', '-File', $linuxHelper, '-Command', 'prepare', '-Version', $version)
            if ($options.distribution) { $linuxArguments += '-Distribution', $options.distribution }
            $steps += New-Step $root $pwsh $linuxArguments
        } elseif ($IsWindows) {
            $steps += New-Step $root $pwsh @('-NoProfile', '-File',
                (Join-Path $scriptDirectory 'release-cpp.ps1'), '-Version', $version)
        } elseif ($IsLinux) {
            $steps += New-Step $root (Resolve-Tool bash) @((Join-Path $scriptDirectory 'release-cpp-linux.sh'), $version)
        } else { throw 'Release and SDK packaging support Windows and Linux' }
    }
    if ($command -eq 'package') {
        if (!$IsWindows) { throw 'The unpacked test package is available on Windows.' }
        $packageRoot = Join-Path $root 'tmp/packaged_build'
        if ($options['frontend-only']) {
            $packageScript = 'update-packaged-frontend.ps1'
            $packageStages = @('Build frontend', 'Refresh package app directory')
        } else {
            $packageScript = 'package-cpp.ps1'
            $packageStages = @('Build frontend', 'Configure native Release build', 'Build native targets',
                'Run CTest', 'Stage and validate unpacked package')
        }
        $packageStep = New-Step $root $pwsh @('-NoProfile', '-File',
            (Join-Path $PSScriptRoot "build/cpp/$packageScript"))
        $packageStep['stages'] = $packageStages
        $packageStep['output'] = $packageRoot
        $steps += $packageStep
    }
    if ("$command/$subject" -eq 'env/shell') {
        $environment.STREAMFIND_DEV_ENTRYPOINT = $PSCommandPath
        $steps += New-Step $root $pwsh @('-NoProfile', '-NoExit', '-Command',
            'function global:sfdev { & $env:STREAMFIND_DEV_ENTRYPOINT @args }; Write-Host "streamfind development shell. Run sfdev help."')
    }
    if ($command -eq 'script') {
        $devRoot = Get-Item -LiteralPath (Join-Path $PSScriptRoot 'dev')
        if ($devRoot.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'The development script directory must be inside the checkout' }
        $scripts = @(Get-DevelopmentScripts $devRoot.FullName | Sort-Object -Property id)
        foreach ($script in $scripts) {
            $interpreter = switch ($script.extension) {
                '.ps1' { $pwsh }
                '.py' { $tools.python }
                '.sh' { Resolve-Tool bash }
                default { if ($IsWindows) { $script.path } }
            }
            $script | Add-Member -NotePropertyName interpreter -NotePropertyValue $interpreter
            $script | Add-Member -NotePropertyName available -NotePropertyValue (
                [bool]($interpreter -and (Test-Path -LiteralPath $interpreter -PathType Leaf)))
        }
        if ($subject -eq 'list') {
            if ($options.json) { ConvertTo-Json -InputObject $scripts -Depth 4 }
            else { $scripts | Format-Table id, available }
            exit 0
        }
        $script = $scripts | Where-Object { $_.id -ceq $scriptId }
        if (!$script) { throw "Unknown development script: $scriptId" }
        $arguments = switch ($script.extension) {
            '.ps1' { '-NoProfile'; '-File'; $script.path }
            { $_ -in '.sh', '.py' } { $script.path }
        }
        if ($subject -eq 'info') {
            [ordered]@{ script = $script; directory = $root; arguments = @($arguments) } | ConvertTo-Json -Depth 5
            exit 0
        }
        if (!$script.available) { throw "Interpreter unavailable for $scriptId. Run sfdev doctor." }
        $steps += New-Step $root $script.interpreter (@($arguments) + $forward)
    }
    if ($command -eq 'configure') {
        $exampleData = Resolve-StreamfindExampleData
        $steps += New-Step $root $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'setup/setup-example-data.ps1'))
        $config = $options.config ?? 'Debug'
        if ($config -cnotin 'Debug', 'Release') { throw 'Use Debug or Release for --config' }
        $cacheFile = Join-Path $tree 'CMakeCache.txt'
        if (Test-Path -LiteralPath $cacheFile -PathType Leaf) {
            if ($IsLinux -and !$options['dry-run']) {
                $cacheText = Get-Content -LiteralPath $cacheFile -Raw
                $mixedLinuxCache = $cacheText -match '(?im)msys64|(^|[=;])/(ucrt64|mingw64|clang64)(/|$)|(?:^|\n)(?:[^=\r\n]+_DIR|CMAKE_PREFIX_PATH|CMAKE_MODULE_PATH):[^=\r\n]*=[^\r\n]*[a-z]:[\\/]|CMAKE_(C|CXX)_COMPILER:[^=]*=[^\r\n]*\.exe|CMAKE_MAKE_PROGRAM:[^=]*=[^\r\n]*\.exe'
                if ($mixedLinuxCache) {
                    $managedBuildRoot = [IO.Path]::GetFullPath((Join-Path $root 'tmp/build'))
                    $managedBuildPrefix = $managedBuildRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
                    $fullTree = [IO.Path]::GetFullPath($tree)
                    if (!$fullTree.StartsWith($managedBuildPrefix, [StringComparison]::OrdinalIgnoreCase)) {
                        throw "Refusing to remove a contaminated Linux build tree outside tmp/build: $fullTree"
                    }
                    Write-Warning "Removing Linux build tree with Windows/MSYS2 CMake paths: $fullTree"
                    Remove-Item -LiteralPath $fullTree -Recurse -Force
                }
            }
        }
        if (Test-Path -LiteralPath $cacheFile -PathType Leaf) {
            $cache = ConvertFrom-StringData ((Get-Content -LiteralPath $cacheFile |
                Where-Object { $_ -match '^(CMAKE_GENERATOR|CMAKE_HOME_DIRECTORY):[^=]+=' } |
                ForEach-Object { $_ -replace ':[^=]+=', '=' }) -join "`n")
            if ($cache.CMAKE_GENERATOR -cne 'Ninja' -or $cache.CMAKE_HOME_DIRECTORY -ne (Join-Path $root 'cpp').Replace('\', '/')) {
                throw 'Incompatible CMake build tree. Preview cleanup with sfdev clean --scope build --dry-run.'
            }
        }
        $steps += New-Step $root $tools.cmake @('--preset', $platform, '-S', (Join-Path $root 'cpp'),
            '-B', $tree, "-DCMAKE_BUILD_TYPE=$config", '-DSTREAMFIND_ENABLED_PLUGINS=ALL',
            "-DSTREAMFIND_DATA_ROOT=$($exampleData.RepositoryRoot)", '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON')
    }
    if ($command -in 'build', 'test' -and $subject -in 'backend', 'all') {
        if (!$options['dry-run'] -and !(Test-Path -LiteralPath (Join-Path $tree 'CMakeCache.txt'))) {
            throw 'Native build is not configured. Run sfdev configure.'
        }
        if ($command -eq 'build') {
            $arguments = @('--build', $tree)
            if ($options.target) { $arguments += '--target', $options.target }
            if ($jobs) { $arguments += '--parallel', $jobs }
            $steps += New-Step $root $tools.cmake $arguments
        } else {
            if (!$options.list) {
                $steps += New-Step $root $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'setup/setup-example-data.ps1'))
            }
            $arguments = @('--test-dir', $tree, '--output-on-failure')
            if ($options.list) { $arguments += '-N' }
            if ($options.filter) { $arguments += '-R', $options.filter }
            if ($options.label) { $arguments += '-L', $options.label }
            if ($jobs) { $arguments += '-j', $jobs }
            $steps += New-Step $root $tools.ctest $arguments
        }
    }
    if ($command -in 'build', 'test', 'check' -and $subject -in 'frontend', 'all') {
        $tasks = switch ($command) {
            build { 'build' }
            check { 'build', 'lint', 'format:check' }
            test { if ($options.watch) { 'test' } else { 'test:run' } }
        }
        foreach ($task in $tasks) {
            $arguments = @('run', $task)
            if ($forward.Count) { $arguments += @('--') + $forward }
            $steps += New-Step $frontend $tools.npm $arguments
        }
    }
    if ($options['dry-run']) {
        [ordered]@{ environment = $environment; steps = $steps } | ConvertTo-Json -Depth 6
        exit 0
    }
    $previousEnvironment = @{}
    $log = $null
    $code = 0
    try {
        foreach ($entry in $environment.GetEnumerator()) {
            $previousEnvironment[$entry.Key] = [Environment]::GetEnvironmentVariable($entry.Key, 'Process')
            [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value, 'Process')
        }
        if ($logExecution) {
            $logDirectory = Join-Path $root 'tmp/logs'
            [void][IO.Directory]::CreateDirectory($logDirectory)
            $log = Join-Path $logDirectory "sfdev-$command-$([guid]::NewGuid().ToString('N')).log"
            if (!$options.json) { Write-Host "Log: $log" }
        }
        foreach ($step in $steps) {
            $stepDescription = $step | ConvertTo-Json -Compress -Depth 4
            if (!$options.json) { Write-Host $stepDescription }
            Push-Location -LiteralPath $step.directory
            try {
                $arguments = $step.arguments
                if ($log) {
                    Add-Content -LiteralPath $log -Value $stepDescription -Encoding utf8
                    & $step.executable @arguments 2>&1 | ForEach-Object {
                        $line = [string]$_
                        Add-Content -LiteralPath $log -Value $line -Encoding utf8
                        if ($options.json) { [Console]::Error.WriteLine($line) }
                        else { $line }
                    }
                } else {
                    & $step.executable @arguments
                }
                $code = $LASTEXITCODE
            } finally { Pop-Location }
            if ($code -ne 0) { break }
        }
    } finally {
        foreach ($entry in $previousEnvironment.GetEnumerator()) {
            [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value, 'Process')
        }
    }
    if ($code -eq 0 -and $releaseCommit) {
        $currentCommit = & $git -C $root rev-parse HEAD
        if ($LASTEXITCODE -ne 0 -or $currentCommit -ne $releaseCommit) { throw 'Source commit changed during release preparation' }
        $changes = & $git -C $root status --porcelain
        if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Checkout changed during release preparation' }
        $releaseIsLinux = [bool]$options.linux -or $IsLinux
        $archiveName = if ($releaseIsLinux) { "streamfind-core-cpp-$version-Linux-x86_64.tgz" }
            else { "streamfind-core-cpp-$version-Windows-x86_64.zip" }
        $archive = Join-Path $root "tmp/release-output/$archiveName"
        [ordered]@{ version = $version; commit = $releaseCommit; archive = $archiveName
            sha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
            cmake = if ($releaseIsLinux -and $IsWindows) { "WSL:$($options.distribution ?? 'Ubuntu')/cmake" } else { $tools.cmake }
            compiler = if ($releaseIsLinux -and $IsWindows) { "WSL:$($options.distribution ?? 'Ubuntu')/g++" } else { $tools.gxx }
            plugins = 'ALL' } |
            ConvertTo-Json | Set-Content -LiteralPath "$archive.provenance.json" -Encoding utf8
    }
    if ($options.json) {
        [ordered]@{ status = $(if ($code -eq 0) { 'ok' } else { 'failed' }); exit_code = $code; log = $log } |
            ConvertTo-Json
    }
    exit $code
} catch {
    [Console]::Error.WriteLine("sfdev: $($_.Exception.Message)")
    exit 1
}
