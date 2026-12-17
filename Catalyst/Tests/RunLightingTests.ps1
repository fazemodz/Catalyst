$ErrorActionPreference = 'Stop'
$engineRoot = Split-Path $PSScriptRoot -Parent
$testBuild = Join-Path $env:TEMP 'CatalystLightingTests'
New-Item -ItemType Directory -Force -Path $testBuild | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vsRoot) { throw 'Visual Studio C++ tools are required.' }
$vcvars = Join-Path $vsRoot 'VC/Auxiliary/Build/vcvars64.bat'
$response = Join-Path $testBuild 'compile.rsp'
$binary = Join-Path $testBuild 'LightingTests.exe'
@(
    '/nologo', '/std:c++20', '/EHsc', '/MDd', '/W4', '/DUNICODE', '/D_UNICODE',
    ('/I"' + (Join-Path $engineRoot '../Lib') + '"'),
    ('/Fo"' + $testBuild + '/"'),
    ('/Fe"' + $binary + '"'),
    ('"' + (Join-Path $PSScriptRoot 'LightingTests.cpp') + '"'),
    ('"' + (Join-Path $engineRoot 'Resources/Material.cpp') + '"'),
    ('"' + (Join-Path $engineRoot 'Scene/AssetDatabase.cpp') + '"'),
    ('"' + (Join-Path $engineRoot '../Lib/Json.cpp') + '"'),
    '/link', 'd3d11.lib', 'd3dcompiler.lib'
) | Set-Content -LiteralPath $response
$compileCommand = 'call "' + $vcvars + '" >nul && cl.exe @"' + $response + '"'
& cmd.exe /d /c $compileCommand
if ($LASTEXITCODE -ne 0) { throw 'Lighting test build failed.' }
Push-Location $engineRoot
try {
    & $binary
    if ($LASTEXITCODE -ne 0) { throw 'Lighting regression checks failed.' }
} finally {
    Pop-Location
}
