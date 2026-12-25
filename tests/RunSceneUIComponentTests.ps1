param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [switch]$Navigation,
    [switch]$PauseLayoutOnly
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$project = Join-Path $repo 'Chapter 9 Texturing/Try2'
$output = Join-Path $PSScriptRoot ".build/scene-ui-components-$Configuration"
New-Item -ItemType Directory -Force $output | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$installation = & $vswhere -latest -prerelease -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Visual Studio C++ tools are required' }
$vcvars = Join-Path $installation 'VC/Auxiliary/Build/vcvars64.bat'
$env:PATH = (Split-Path $vswhere) + ';' + $env:PATH
$environmentLines = & cmd.exe /d /s /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the C++ compiler environment' }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
$objectPath = Join-Path $project "Try2/x64/$Configuration"
$objects = @(Get-ChildItem -LiteralPath $objectPath -Filter '*.obj' | Where-Object Name -ne 'Try2.obj')
if (!$Navigation)
{
    # MSBuild leaves excluded objects behind when an ON build is followed by an OFF build.
    $objects = @($objects | Where-Object {
        $_.Name -notlike 'Navigation*.obj' -and $_.Name -notlike 'NavMesh*.obj' -and
            $_.Name -notlike 'Recast*.obj' -and $_.Name -notlike 'Detour*.obj'
    })
}
$objects = @($objects | Select-Object -ExpandProperty FullName)
if (!(Test-Path (Join-Path $objectPath 'SceneUI.obj'))) { throw 'Build Try2.sln for the selected configuration first' }
$compilerArgs = @('/nologo', '/std:c++20', '/EHsc', '/utf-8', '/DUNICODE', '/D_UNICODE', '/DTRACY_ENABLE',
    "/I$project", "/I$(Join-Path $repo 'Common')", "/I$(Join-Path $repo 'external/tracy/public')",
    "/Fo$output\", "/Fd$output\", "/Fe$output\SceneUIComponentTests.exe", (Join-Path $PSScriptRoot 'SceneUIComponentTests.cpp'))
if ($Configuration -eq 'Debug') { $compilerArgs = @('/MDd', '/D_DEBUG') + $compilerArgs }
else { $compilerArgs = @('/MD', '/DNDEBUG') + $compilerArgs }
$compilerArgs += $objects
$compilerArgs += @('/link', (Join-Path $repo "external/enkiTS/.build/x64/$Configuration/enkiTS.lib"),
    (Join-Path $repo "external/lua/.build/x64/$Configuration/Lua.lib"), (Join-Path $repo 'Libs/assimp-vc143-mt.lib'),
    'user32.lib', 'gdi32.lib', 'shell32.lib', 'shlwapi.lib', 'ole32.lib', 'comdlg32.lib', 'oleaut32.lib', 'advapi32.lib',
    'd3d12.lib', 'dxgi.lib', 'd3dcompiler.lib')
& cl.exe @compilerArgs
if ($LASTEXITCODE -ne 0) { throw 'UI component test did not compile' }
$env:PATH = (Join-Path $project 'dlls') + ';' + $env:PATH
$testArgs = @($project, $output)
if ($PauseLayoutOnly) {
    $testArgs = @('--pause-layout-only')
}
& (Join-Path $output 'SceneUIComponentTests.exe') @testArgs
if ($LASTEXITCODE -ne 0) { throw 'UI component test failed' }
