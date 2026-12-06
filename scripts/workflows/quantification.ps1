[CmdletBinding()]
param(
    [string]$ProjectName = '',
    [string]$ServiceEndpoint = '',
    [switch]$WithoutInternalStandards,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
. (Join-Path $repoRoot 'scripts/workflows/_lib/workflow-project-common.ps1')
$dataRoot = Get-StreamfindDataRoot -RepositoryRoot $repoRoot
$templateName = if ($WithoutInternalStandards) { 'mrm-calibration-no-internal-standards.json' } else { 'mrm-calibration.json' }
$templatePath = Join-Path $repoRoot "cpp/plugins/mass_spec/resources/workflows/$templateName"
$workflow = Get-Content -LiteralPath $templatePath -Raw | ConvertFrom-Json
Resolve-WorkflowExampleDataReferences -Value $workflow -DataRoot $dataRoot | Out-Null
$mode = if ($WithoutInternalStandards) { 'without internal standards' } else { 'with internal standards' }
if (-not $ProjectName) {
    $projectMode = if ($WithoutInternalStandards) { 'without-internal-standards' } else { 'with-internal-standards' }
    $ProjectName = "dev-mrm-quantification-$projectMode"
}
$workflow.metadata.name = "MRM quantification $mode (development)"
$workflow.metadata.description = "Editable MRM calibration and quantification demo $mode, using the configured shared streamfind.data assets."

New-StreamfindWorkflowProject -RepositoryRoot $repoRoot -ProjectName $ProjectName `
    -Workflow $workflow -Description $workflow.metadata.description -ServiceEndpoint $ServiceEndpoint -Force:$Force
