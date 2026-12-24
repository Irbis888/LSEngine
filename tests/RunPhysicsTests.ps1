param()
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$output = Join-Path $PSScriptRoot '.build'
New-Item -ItemType Directory -Force $output | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Visual Studio C++ tools are required.' }
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$environmentLines = & cmd.exe /d /s /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the C++ compiler environment.' }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
$project = Join-Path $repo 'Chapter 9 Texturing\Try2'
$msbuild = Join-Path $installation 'MSBuild\Current\Bin\MSBuild.exe'
& $msbuild (Join-Path $repo 'external\enkiTS\enkiTS.vcxproj') /nologo /verbosity:minimal /p:Configuration=Release /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw 'enkiTS library did not build.' }
$compilerArgs = @('/nologo', '/MD', '/std:c++20', '/EHsc', '/O2', '/W3',
    "/I$project", "/I$(Join-Path $repo 'Common')",
    "/I$(Join-Path $repo 'external\enkiTS\src')",
    "/I$(Join-Path $repo 'external\tracy\public')",
    "/Fo$output\", "/Fe$output\PhysicsBroadPhaseTests.exe",
    (Join-Path $PSScriptRoot 'PhysicsBroadPhaseTests.cpp'),
    (Join-Path $PSScriptRoot 'PhysicsNarrowPhaseTests.cpp'),
    (Join-Path $project 'PhysicsSystem.cpp'),
    (Join-Path $project 'JobSystem.cpp'),
    (Join-Path $repo 'Common\GameTimer.cpp'),
    '/link', (Join-Path $repo 'external\enkiTS\.build\x64\Release\enkiTS.lib'))
& cl.exe @compilerArgs
if ($LASTEXITCODE -ne 0) { throw 'Physics tests did not compile.' }
& (Join-Path $output 'PhysicsBroadPhaseTests.exe') (Join-Path $project 'Scenes\PhysicsStress256.json') (Join-Path $project 'Scenes\PhysicsMixed512.json')
if ($LASTEXITCODE -ne 0) { throw 'Physics tests failed.' }


$msbuild = Join-Path $installation 'MSBuild\Current\Bin\MSBuild.exe'
& $msbuild (Join-Path $repo 'external\enkiTS\enkiTS.vcxproj') /nologo /verbosity:minimal /p:Configuration=Release /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw 'enkiTS library did not build.' }
$sceneCompilerArgs = @('/nologo', '/MD', '/std:c++20', '/permissive', '/EHsc', '/O2', '/W3',
    "/I$project", "/I$(Join-Path $repo 'external\enkiTS\src')", "/I$(Join-Path $repo 'Common')",
    "/I$(Join-Path $repo 'external\tracy\public')",
    "/Fo$output\", "/Fe$output\SceneLoadingTests.exe",
    (Join-Path $PSScriptRoot 'SceneLoadingTests.cpp'),
    (Join-Path $project 'SceneSerializer.cpp'), (Join-Path $project 'Terrain.cpp'), (Join-Path $project 'AssetPaths.cpp'),
    (Join-Path $project 'AnimationSystem.cpp'), (Join-Path $project 'AnimationGraphResource.cpp'),
    (Join-Path $project 'AnimationGraphPlayback.cpp'), (Join-Path $project 'SkeletalImport.cpp'),
    (Join-Path $project 'ResourceManager.cpp'), (Join-Path $project 'ImageIO.cpp'), (Join-Path $project 'JobSystem.cpp'),
    (Join-Path $repo 'Common\DDSTextureLoader.cpp'),
    '/link', (Join-Path $repo 'external\enkiTS\.build\x64\Release\enkiTS.lib'), 'd3d12.lib', 'dxgi.lib',
    (Join-Path $repo 'Libs\assimp-vc143-mt.lib'))
& cl.exe @sceneCompilerArgs
if ($LASTEXITCODE -ne 0) { throw 'Scene loader tests did not compile.' }
$env:PATH = (Join-Path $project 'dlls') + ';' + $env:PATH
& (Join-Path $output 'SceneLoadingTests.exe') (Join-Path $project 'Scenes\PhysicsMixed512.json') (Join-Path $output 'MixedSceneSnapshot.json')
if ($LASTEXITCODE -ne 0) { throw 'Scene loader tests failed.' }

