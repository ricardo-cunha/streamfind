[CmdletBinding()]
param(
    [string]$ProjectName = 'dev-generic-nodes',
    [string]$ServiceEndpoint = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
. (Join-Path $repoRoot 'scripts/workflows/_lib/workflow-project-common.ps1')

$workflow = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'templates/generic-nodes.json') -Raw | ConvertFrom-Json
$fixtureRoot = Join-Path $PSScriptRoot 'fixtures/generic-nodes'
$paths = @('sample-a.csv', 'sample-b.csv' | ForEach-Object {
    (Resolve-Path -LiteralPath (Join-Path $fixtureRoot $_)).Path
})
$emptyTable = (Resolve-Path -LiteralPath (Join-Path $fixtureRoot 'empty-table.csv')).Path
$output = Join-Path $repoRoot "tmp/projects/$ProjectName-output.csv"
foreach ($operation in $workflow.operations) {
    switch ($operation.id) {
        1 { $operation.parameters.paths = $paths }
        5 { $operation.parameters.csv_input_path = $emptyTable }
        4 { $operation.parameters.csv_path = $output }
    }
}
New-StreamfindWorkflowProject -RepositoryRoot $repoRoot -ProjectName $ProjectName `
    -Workflow $workflow -Description $workflow.metadata.description -ServiceEndpoint $ServiceEndpoint -Force:$Force
