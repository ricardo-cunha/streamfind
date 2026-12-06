<# Build and package the authoritative C++ backend release. #>
[CmdletBinding()]
param(
    [ValidatePattern('^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$')][string]$Version,
    [switch]$SkipTests,
    [string]$Plugins = 'ALL',
    [ValidateSet('Debug', 'Release')][string]$Config = 'Release'
)

. "$PSScriptRoot\..\..\build\build-common.ps1"
. "$PSScriptRoot\..\..\setup\example-data-common.ps1"
. "$PSScriptRoot\..\release-common.ps1"

$root = $Script:REPO_ROOT
$versionFile = Join-Path $root 'VERSION'
$canonicalVersion = (Get-Content -Raw $versionFile).Trim()
if ([string]::IsNullOrWhiteSpace($Version)) { $Version = $canonicalVersion }
if ($canonicalVersion -ne $Version) {
    throw "Release version $Version does not match canonical version $canonicalVersion in $versionFile"
}
$env:STREAMFIND_PACKAGE_VERSION = $Version
$buildDir = Join-Path $root 'tmp\build\windows\core'
$frontendDir = Join-Path $root 'frontend'
$frontendDist = Join-Path $frontendDir 'dist'
$toolchain = Initialize-MinGWUcrt64
$exampleData = Resolve-StreamfindExampleData -Ensure
$cmake = $toolchain.CMake
$ninja = $toolchain.Ninja
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $buildDir
Write-Log "Building frontend application..."
Push-Location $frontendDir
try {
    & npm.cmd run build
    if ($LASTEXITCODE -ne 0) { throw "Frontend build failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
if (-not (Test-Path (Join-Path $frontendDist 'index.html'))) { throw 'Frontend build did not produce dist/index.html' }
Write-ReleaseLog "Building C++ backend ($Config)..."
& $cmake -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_C_COMPILER=$($toolchain.CCompiler)" `
    "-DCMAKE_CXX_COMPILER=$($toolchain.CxxCompiler)" "-DCMAKE_BUILD_TYPE=$Config" `
    "-DSTREAMFIND_MINGW_RUNTIME_DIR=$($toolchain.Bin)" `
    "-DCMAKE_PREFIX_PATH=$($toolchain.Root)\ucrt64" `
    "-DSTREAMFIND_ENABLED_PLUGINS=$($Plugins -replace ',', ';')" `
    -DSTREAMFIND_BUILD_TESTS=ON -DSTREAMFIND_BUILD_SHARED=OFF `
    "-DSTREAMFIND_DATA_ROOT=$($exampleData.RepositoryRoot)" `
    -DSTREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT=ON `
    "-DSTREAMFIND_APP_DIR=$frontendDist" `
    "-B $buildDir" "-S $(Join-Path $root 'cpp')"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }
& $cmake --build $buildDir --config $Config -j 8
if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }
if (-not $SkipTests) {
    $ctest = Get-CTest
    & $ctest --test-dir $buildDir -C $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "C++ CTest failed ($LASTEXITCODE)" }
}

$cpack = Get-CPack
$cpackDir = Join-Path $root 'tmp\build\cpack-out-cpp'
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $cpackDir
& $cpack -G ZIP -C $Config -B $cpackDir --config $buildDir/CPackConfig.cmake
if ($LASTEXITCODE -ne 0) { throw "CPack failed ($LASTEXITCODE)" }
$built = Get-ChildItem (Join-Path $cpackDir "streamfind-core-cpp-$Version-Windows-*.zip") | Select-Object -First 1
if (-not $built) { throw "C++ archive not produced for $Version" }
$verifyDir = Join-Path $root 'tmp\build\package-verify\cpp'
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $verifyDir
Expand-Archive -Path $built.FullName -DestinationPath $verifyDir
$packageRoot = Get-ChildItem -Path $verifyDir -Directory | Select-Object -First 1
if (-not $packageRoot) { throw 'C++ archive has no top-level package directory' }
Assert-CppDistributionPayload $packageRoot.FullName
$python = if ($env:STREAMFIND_PYTHON) { $env:STREAMFIND_PYTHON } else { Join-Path $root '.venv\Scripts\python.exe' }
if (-not (Test-Path $python)) { throw "Repository Python environment is missing: $python" }
& $python (Join-Path $root 'scripts\test\packaged\validate_native_dependencies.py') $packageRoot.FullName '--platform' 'windows'
if ($LASTEXITCODE -ne 0) { throw "Windows native dependency closure validation failed ($LASTEXITCODE)" }
$powerShell7 = (Get-Command pwsh -ErrorAction Stop).Source
& $powerShell7 -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'scripts/test/packaged/test-packaged-mcp.ps1') `
    -PackageRoot $packageRoot.FullName
if ($LASTEXITCODE -ne 0) { throw "Packaged C++ MCP smoke test failed ($LASTEXITCODE)" }
$runtimeArchive = Join-Path $Script:RELEASE_OUTPUT "streamfind-core-cpp-$Version-Windows-x86_64.zip"
Move-Item $built.FullName $runtimeArchive -Force
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $cpackDir
Write-ReleaseChecksums $Version
Write-ReleaseLog "C++ runtime archive written to $Script:RELEASE_OUTPUT"
