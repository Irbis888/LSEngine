param([ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$project = Join-Path $repo 'Chapter 9 Texturing\Try2'
$output = Join-Path $PSScriptRoot ".build\navigation-$Configuration"
New-Item -ItemType Directory -Force $output | Out-Null
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Visual Studio C++ tools are required.' }
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$environmentLines = & cmd.exe /d /s /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the C++ compiler environment.' }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
$recast = Join-Path $repo 'external\recastnavigation\Recast'
$detour = Join-Path $repo 'external\recastnavigation\Detour'
$sources = @(
    (Join-Path $PSScriptRoot 'NavigationCoreTests.cpp'),
    (Join-Path $project 'Navigation\NavigationTypes.cpp'),
    (Join-Path $project 'Navigation\NavigationGeometry.cpp'),
    (Join-Path $project 'Navigation\RecastBuilder.cpp'),
    (Join-Path $project 'Navigation\NavMeshAsset.cpp'),
    (Join-Path $project 'Navigation\NavigationDebugRenderer.cpp')
)
$sources += Get-ChildItem -LiteralPath (Join-Path $recast 'Source') -Filter '*.cpp' | ForEach-Object FullName
$sources += Get-ChildItem -LiteralPath (Join-Path $detour 'Source') -Filter '*.cpp' | ForEach-Object FullName
$compilerArgs = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/DLSENGINE_WITH_NAVIGATION=1',
    "/I$project", "/I$(Join-Path $repo 'Common')", "/I$(Join-Path $repo 'external\tracy\public')",
    "/I$(Join-Path $recast 'Include')", "/I$(Join-Path $detour 'Include')", "/Fo$output\", "/Fd$output\",
    "/Fe$output\NavigationCoreTests.exe") + $sources
if ($Configuration -eq 'Debug') { $compilerArgs += @('/MDd', '/Od', '/Zi', '/D_DEBUG') }
else { $compilerArgs += @('/MD', '/O2', '/DNDEBUG') }
& cl.exe @compilerArgs
if ($LASTEXITCODE -ne 0) { throw 'Navigation tests did not compile.' }
$testExecutable = Join-Path $output 'NavigationCoreTests.exe'
& $testExecutable $output
$testExitCode = $LASTEXITCODE
if ($testExitCode -ne 0) { throw "Navigation tests failed: $testExitCode" }
