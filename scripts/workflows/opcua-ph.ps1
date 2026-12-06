[CmdletBinding()]
param(
    [string]$ProjectName = 'dev-opcua-ph-meter',
    [string]$ServiceEndpoint = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
. (Join-Path $repoRoot 'scripts/workflows/_lib/workflow-project-common.ps1')

$workflowPath = Join-Path $repoRoot 'cpp/plugins/sensors/resources/workflows/explore-and-process-opcua-data.json'
$workflow = Get-Content -LiteralPath $workflowPath -Raw | ConvertFrom-Json
$workflow.metadata.name = 'OPC UA pH meter demo'
$workflow.metadata.description = 'Explore the local LADS pH meter server, read pH and temperature values, capture a bounded time series, validate it, and calculate resampled and rolling measurements.'

New-StreamfindWorkflowProject -RepositoryRoot $repoRoot -ProjectName $ProjectName `
    -Workflow $workflow -Description $workflow.metadata.description -ServiceEndpoint $ServiceEndpoint -Force:$Force
