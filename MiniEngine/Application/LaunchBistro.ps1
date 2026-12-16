param(
    [ValidateSet('Release', 'Profile')]
    [string]$Configuration = 'Release',
    [switch]$RecordCsv
)

$ErrorActionPreference = 'Stop'
$appDirectory = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\Build\x64\$Configuration\Output\MiniEngine"))
$app = Join-Path $appDirectory 'MiniEngine.exe'
$scene = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\Assets\Scenes\Bistro.scene.json'))
$bistroModel = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\Assets\Bistro\prepared\bistro.gltf'))

if (!(Test-Path -LiteralPath $app)) {
    throw "Build MiniEngine/Application/MiniEngine.vcxproj in $Configuration x64 first."
}
if (!(Test-Path -LiteralPath $scene)) {
    throw "Scene file not found: $scene"
}
if (!(Test-Path -LiteralPath $bistroModel)) {
    throw 'Run python Assets/Bistro/prepare.py first.'
}

Push-Location -LiteralPath $appDirectory
try {
    $profileDirectory = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\tmp\miniengine-profile'))
    & $app -scene $scene -speed 5 -profile-dir $profileDirectory -profile-csv ([int]$RecordCsv.IsPresent)
}
finally {
    Pop-Location
}
