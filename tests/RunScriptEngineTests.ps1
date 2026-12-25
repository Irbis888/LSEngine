param(
    [ValidateSet('Debug','Release')][string]$Configuration = 'Debug',
    [string]$PlatformToolset = '',
    [switch]$PointerGeometryOnly,
    [switch]$Navigation,
    [switch]$InstallDemoAsset,
    [switch]$DebugSmoke
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
if ($DebugSmoke) { $Navigation = $true }
if ($InstallDemoAsset -and (!$Navigation -or $DebugSmoke)) { throw 'InstallDemoAsset requires the full Navigation test.' }
$testName = if ($DebugSmoke) { 'NavigationDebugTests' } else { 'ScriptEngineTests' }
$variant = if ($DebugSmoke) { "navigation-debug-$Configuration" } elseif ($Navigation) { "script-tests-navigation-$Configuration" } else { "script-tests-$Configuration" }
$output = Join-Path $PSScriptRoot ".build\$variant"
New-Item -ItemType Directory -Force $output | Out-Null
$programFilesX86 = ${env:ProgramFiles(x86)}
if (!$programFilesX86) { $programFilesX86 = 'C:\Program Files (x86)' }
$vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -prerelease -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Visual Studio C++ tools are required.' }
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$env:PATH = (Split-Path $vswhere) + ';' + $env:PATH # vcvars64.bat calls vswhere by name.
$environmentLines = & cmd.exe /d /s /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the C++ compiler environment.' }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
$project = Join-Path $repo 'Chapter 9 Texturing\Try2'
$msbuild = Join-Path $installation 'MSBuild\Current\Bin\MSBuild.exe'
$toolsetArgs = @()
if ($PlatformToolset) {
    $toolsetArgs += "/p:PlatformToolset=$PlatformToolset"
}
& $msbuild (Join-Path $repo 'external\enkiTS\enkiTS.vcxproj') /nologo /verbosity:minimal "/p:Configuration=$Configuration" /p:Platform=x64 @toolsetArgs
if ($LASTEXITCODE -ne 0) { throw 'enkiTS library did not build.' }
& $msbuild (Join-Path $repo 'external/lua/Lua.vcxproj') /nologo /verbosity:minimal "/p:Configuration=$Configuration" /p:Platform=x64 @toolsetArgs
if ($LASTEXITCODE -ne 0) { throw 'Lua library did not build.' }
$navigationSources = @()
$navigationOptions = @()
if ($Navigation) {
    $navigationOptions = @('/DLSENGINE_WITH_NAVIGATION=1',
        "/I$(Join-Path $repo 'external/recastnavigation/Recast/Include')",
        "/I$(Join-Path $repo 'external/recastnavigation/Detour/Include')")
    $navigationSources = @(
        (Join-Path $project 'Navigation/NavigationTypes.cpp'),
        (Join-Path $project 'Navigation/NavigationGeometry.cpp'),
        (Join-Path $project 'Navigation/RecastBuilder.cpp'),
        (Join-Path $project 'Navigation/NavMeshAsset.cpp'),
        (Join-Path $project 'Navigation/NavigationSystem.cpp'),
        (Join-Path $project 'Navigation/NavigationDebugRenderer.cpp'),
        (Join-Path $project 'Navigation/NavigationScriptBindings.cpp'))
    $navigationSources += Get-ChildItem (Join-Path $repo 'external/recastnavigation/Recast/Source/*.cpp') | ForEach-Object { $_.FullName }
    $navigationSources += Get-ChildItem (Join-Path $repo 'external/recastnavigation/Detour/Source/*.cpp') | ForEach-Object { $_.FullName }
}
$compilerArgs = @('/nologo', '/MP2', '/std:c++20', '/permissive', '/EHsc', '/W3', '/utf-8', '/DUNICODE', '/D_UNICODE') + $navigationOptions + @(
    "/I$project", "/I$(Join-Path $repo 'external/lua/lua-5.5.1/src')", "/I$(Join-Path $repo 'IMGUI_works\src')", "/I$(Join-Path $repo 'IMGUI_works/ThirdParty/imgui')", "/I$(Join-Path $repo 'external\enkiTS\src')", "/I$(Join-Path $repo 'Common')", "/I$(Join-Path $repo 'external\tracy\public')",
    "/Fo$output\", "/Fd$output\", "/Fe$output\$testName.exe",
    (Join-Path $PSScriptRoot "$testName.cpp"), (Join-Path $repo 'IMGUI_works/src/Editor/EditorSceneIO.cpp'),
    (Join-Path $project 'ScriptRuntime.cpp'), (Join-Path $project 'ScriptSystem.cpp'), (Join-Path $project 'SceneUI.cpp'), (Join-Path $project 'AssetPaths.cpp'),
    (Join-Path $project 'ParticleSystem.cpp'), (Join-Path $project 'AnimationSystem.cpp'),
    (Join-Path $project 'AnimationGraphResource.cpp'), (Join-Path $project 'AnimationGraphPlayback.cpp'),
    (Join-Path $project 'AnimationDemoController.cpp'), (Join-Path $project 'SkeletalImport.cpp'),
    (Join-Path $project 'Engine.cpp'), (Join-Path $project 'Project.cpp'), (Join-Path $project 'SceneSerializer.cpp'), (Join-Path $project 'Terrain.cpp'), (Join-Path $project 'TerrainSystem.cpp'), (Join-Path $project 'D3DTerrain.cpp'), (Join-Path $project 'D3DEditorViewport.cpp'), (Join-Path $project 'D3DSurfaceMaterials.cpp'), (Join-Path $project 'CameraControllerSystem.cpp'),
    (Join-Path $project 'PhysicsSystem.cpp'), (Join-Path $project 'SceneFactory.cpp'), (Join-Path $project 'DemoScene.cpp'),
    (Join-Path $project 'RenderSystem.cpp'), (Join-Path $project 'ParticleSystem.cpp'),
    (Join-Path $project 'AnimationSystem.cpp'), (Join-Path $project 'AnimationGraphResource.cpp'),
    (Join-Path $project 'AnimationGraphPlayback.cpp'), (Join-Path $project 'AnimationDemoController.cpp'),
    (Join-Path $project 'SkeletalImport.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_draw.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_tables.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_widgets.cpp'),
    (Join-Path $repo 'Common\GameTimer.cpp'),
    (Join-Path $project 'ResourceManager.cpp'), (Join-Path $project 'ImageIO.cpp'), (Join-Path $project 'JobSystem.cpp'), (Join-Path $project 'D3DRenderAdapter.cpp'),
    (Join-Path $project 'd3dUtils.cpp'), (Join-Path $project 'FrameRes.cpp'),
    (Join-Path $project 'D3DDebugGeometry.cpp'),
    (Join-Path $project 'Commons.cpp'),
    (Join-Path $repo 'Common\DDSTextureLoader.cpp'), (Join-Path $repo 'Common\MathHelper.cpp'),
    (Join-Path $repo 'Chapter 9 Texturing\TexColumns\CustomBuffer.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui.cpp'), (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_draw.cpp'),
    (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_widgets.cpp'), (Join-Path $repo 'IMGUI_works/ThirdParty/imgui/imgui_tables.cpp')) + $navigationSources + @(
    '/link', (Join-Path $repo "external/enkiTS/.build/x64/$Configuration/enkiTS.lib"), (Join-Path $repo "external/lua/.build/x64/$Configuration/Lua.lib"), (Join-Path $repo 'Libs\assimp-vc143-mt.lib'), 'd3d12.lib', 'dxgi.lib', 'd3dcompiler.lib', 'user32.lib', 'Shlwapi.lib')
if ($Configuration -eq 'Debug') { $compilerArgs = @('/MDd','/Od','/Z7','/D_DEBUG') + $compilerArgs }
else { $compilerArgs = @('/MD','/O2','/DNDEBUG') + $compilerArgs }
& cl.exe @compilerArgs
if ($LASTEXITCODE -ne 0) { throw 'Script integration tests did not compile.' }
$env:PATH = (Join-Path $project 'dlls') + ';' + $env:PATH
Push-Location $project
try {
    # Expected script errors go to stderr; Windows PowerShell 5.1 would make them terminating.
    $ErrorActionPreference = 'Continue'
    $testArgs = @($project, (Join-Path $output 'fixtures'))
    if ($PointerGeometryOnly) {
        $testArgs += '--pointer-geometry-only'
    }
    & (Join-Path $output "$testName.exe") @testArgs
    if ($LASTEXITCODE -ne 0) { throw 'Script integration tests failed.' }
    if ($InstallDemoAsset) {
        $asset = Join-Path $output 'fixtures/Lua assets тест/Assets/Navigation/NavigationDemo.lsnavmesh'
        if (!(Test-Path $asset -PathType Leaf)) { throw 'Validated navigation demo asset is missing.' }
        $destination = Join-Path $project 'Assets/Navigation/NavigationDemo.lsnavmesh'
        New-Item -ItemType Directory -Force (Split-Path $destination -Parent) | Out-Null
        Copy-Item $asset $destination -Force
        Write-Output "Installed validated navigation demo asset: $destination"
    }
} finally { Pop-Location }
