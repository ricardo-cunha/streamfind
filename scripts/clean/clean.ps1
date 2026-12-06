#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$RepositoryRoot,
    [Parameter(Mandatory = $true)][ValidateSet('build', 'after-tests', 'all-temp')][string]$Scope,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $RepositoryRoot -ErrorAction Stop).Path
$tempRoot = Join-Path $root 'tmp'
$buildRoot = Join-Path $tempRoot 'build'
$platform = if ($IsWindows) { 'windows/core' } else { 'linux/core' }
$tree = Join-Path $tempRoot "build/$platform"
$preservedNames = @('build', 'packaged_build', 'release-output')
$parents = if ($Scope -eq 'build') { @($tempRoot, $buildRoot) } else { @($tempRoot) }

foreach ($parent in $parents) {
    $item = Get-Item -LiteralPath $parent -Force -ErrorAction SilentlyContinue
    if ($item -and (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint))) {
        throw "Cleanup requires a real directory: $parent"
    }
}
if ($Scope -eq 'after-tests') {
    foreach ($name in $preservedNames) {
        $preservedPath = Join-Path $tempRoot $name
        $item = Get-Item -LiteralPath $preservedPath -Force -ErrorAction SilentlyContinue
        if ($item -and (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint))) {
            throw "Preserved cleanup path must be a real directory: $preservedPath"
        }
    }
}

$targets = if ($Scope -eq 'build') {
    Get-Item -LiteralPath $tree -Force -ErrorAction SilentlyContinue
} elseif ($Scope -eq 'after-tests' -and (Test-Path -LiteralPath $tempRoot)) {
    Get-ChildItem -LiteralPath $tempRoot -Force | Where-Object { $_.Name -notin $preservedNames }
} elseif (Test-Path -LiteralPath $tempRoot) {
    Get-ChildItem -LiteralPath $tempRoot -Force
}
$links = @()
foreach ($target in $targets) {
    if ($target.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        $links += $target
    } elseif ($target.PSIsContainer) {
        $links += @(Get-ChildItem -LiteralPath $target.FullName -Recurse -Force -Attributes ReparsePoint)
    }
    "Remove $($target.FullName)"
}
foreach ($link in $links) { "Remove link entry $($link.FullName)" }
if (-not $DryRun) {
    foreach ($link in $links | Sort-Object { $_.FullName.Length } -Descending) {
        Remove-Item -LiteralPath $link.FullName -Force
    }
    foreach ($target in $targets) {
        if (Test-Path -LiteralPath $target.FullName) {
            Remove-Item -LiteralPath $target.FullName -Recurse -Force
        }
    }
}
