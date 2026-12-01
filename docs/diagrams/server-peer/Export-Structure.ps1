[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string] $StructurizrWar
)

$ErrorActionPreference = 'Stop'
$warPath = (Resolve-Path -LiteralPath $StructurizrWar).Path
$source = Join-Path $PSScriptRoot 'workspace.dsl'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$output = New-Item -ItemType Directory -Force -Path (Join-Path $repo ".runtime/server-peer-design/render-$([guid]::NewGuid())")

function Invoke-Structurizr {
    param([string[]] $CommandArguments)
    & java '-Dfile.encoding=UTF-8' -jar $warPath @CommandArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Structurizr $($CommandArguments[0]) failed with exit code $LASTEXITCODE."
    }
}

Invoke-Structurizr @('validate', '-workspace', $source)
Invoke-Structurizr @('export', '-workspace', $source, '-format', 'json', '-output', $output.FullName)
$workspacePath = Join-Path $output.FullName 'workspace.json'
$model = Get-Content -LiteralPath $workspacePath -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable

# Put the two server entry points on the same side of the client.
$runtime = $model.views.containerViews | Where-Object key -EQ 'runtime-structure'
[void] $runtime.Remove('automaticLayout')
$runtime.dimensions = @{ width = 1760; height = 930 }
$runtimePositions = @{
    'WarOfDimension' = @(160, 340)
    'Lobby_Server' = @(1160, 110)
    'Game_Server' = @(1160, 570)
}
$system = $model.model.softwareSystems | Where-Object id -EQ $runtime.softwareSystemId
foreach ($container in $system.containers) {
    $element = $runtime.elements | Where-Object id -EQ $container.id
    if (-not $element -or -not $runtimePositions.ContainsKey($container.name)) {
        throw "Missing layout for $($container.name) in $($runtime.key)."
    }
    $element.x, $element.y = $runtimePositions[$container.name]
}

# Keep the four links on the sides of a diamond so they never cross.
$deployment = $model.views.deploymentViews | Where-Object key -EQ 'deployment-2x2'
[void] $deployment.Remove('automaticLayout')
$deployment.dimensions = @{ width = 2240; height = 1510 }
$positions = @{
    'game-01' = @(160, 600)
    'game-02' = @(1660, 600)
    'lobby-01' = @(910, 170)
    'lobby-02' = @(910, 1030)
}
foreach ($node in ($model.model.deploymentNodes | Where-Object environment -EQ $deployment.environment)) {
    $element = $deployment.elements | Where-Object id -EQ $node.containerInstances[0].id
    if (-not $element -or -not $positions.ContainsKey($node.name)) {
        throw "Missing layout for $($node.name) in $($deployment.key)."
    }
    $element.x, $element.y = $positions[$node.name]
}

$layout = Join-Path $output.FullName 'layout-workspace.json'
$model | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath $layout -Encoding utf8
Invoke-Structurizr @('export', '-workspace', $layout, '-format', 'svg', '-output', $output.FullName)
$names = @('runtime-structure.svg', 'deployment-2x2.svg', 'lobby-components.svg', 'game-components.svg')
$diagrams = foreach ($name in $names) {
    Get-Item -LiteralPath (Join-Path $output.FullName $name)
}
foreach ($diagram in $diagrams) {
    Copy-Item -LiteralPath $diagram.FullName -Destination (Join-Path $PSScriptRoot $diagram.Name)
}
