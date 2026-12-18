param(
    [ValidateSet('Release', 'Profile')]
    [string]$Configuration = 'Release',
    [switch]$RecordCsv
)

$ErrorActionPreference = 'Stop'
$appDirectory = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\Build\x64\$Configuration\Output\MiniEngine"))
$app = Join-Path $appDirectory 'MiniEngine.exe'
$scene = Join-Path $appDirectory 'Assets\Scenes\Bistro.scene.json'
$bistroModel = Join-Path $appDirectory 'Assets\Bistro\prepared\bistro.gltf'

if (!(Test-Path -LiteralPath $app)) {
    throw "Build MiniEngine/Application/MiniEngine.vcxproj in $Configuration x64 first."
}
if (!(Test-Path -LiteralPath $scene)) {
    throw "Scene file not found: $scene"
}
if (!(Test-Path -LiteralPath $bistroModel)) {
    throw 'Run python Assets/Bistro/prepare.py, then rebuild MiniEngine to deploy Assets.'
}

Push-Location -LiteralPath $appDirectory
try {
    if ($Configuration -eq 'Release') {
        if ($RecordCsv) { throw 'CSV recording requires -Configuration Profile.' }
        & $app -scene Bistro.scene.json -speed 5
        return
    }
    $profileDirectory = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\tmp\miniengine-profile'))
    & $app -scene Bistro.scene.json -speed 5 -profile-dir $profileDirectory -profile-csv ([int]$RecordCsv.IsPresent)
}
finally {
    Pop-Location
}
