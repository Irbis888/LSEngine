$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$output = Join-Path $PSScriptRoot '.build\texture-tests'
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
& $msbuild (Join-Path $repo 'external\enkiTS\enkiTS.vcxproj') /nologo /verbosity:minimal /p:Configuration=Debug /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw 'enkiTS library did not build.' }
& $msbuild (Join-Path $repo 'external/lua/Lua.vcxproj') /nologo /verbosity:minimal /p:Configuration=Debug /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw 'Lua library did not build.' }
$compilerArgs = @('/nologo', '/MP2', '/std:c++20', '/permissive', '/EHsc', '/MDd', '/Od', '/Zi', '/W3', '/D_DEBUG', '/DUNICODE', '/D_UNICODE',
    "/I$project", "/I$(Join-Path $repo 'external/lua/lua-5.5.1/src')", "/I$(Join-Path $repo 'IMGUI_works\src')", "/I$(Join-Path $repo 'IMGUI_works/ThirdParty/imgui')", "/I$(Join-Path $repo 'external\enkiTS\src')", "/I$(Join-Path $repo 'Common')", "/I$(Join-Path $repo 'external\tracy\public')",
    "/Fo$output\", "/Fd$output\", "/Fe$output\TextureLoadingTests.exe",
    (Join-Path $PSScriptRoot 'TextureLoadingTests.cpp'), (Join-Path $PSScriptRoot 'ImageIOTests.cpp'), (Join-Path $PSScriptRoot 'ResourceStreamingTests.cpp'), (Join-Path $PSScriptRoot 'SceneSwitchStreamingTests.cpp'),
    (Join-Path $project 'Engine.cpp'), (Join-Path $project 'Project.cpp'), (Join-Path $project 'AssetPaths.cpp'), (Join-Path $project 'ScriptRuntime.cpp'), (Join-Path $project 'ScriptSystem.cpp'), (Join-Path $project 'SceneSerializer.cpp'), (Join-Path $project 'Terrain.cpp'), (Join-Path $project 'TerrainSystem.cpp'), (Join-Path $project 'D3DTerrain.cpp'), (Join-Path $project 'D3DEditorViewport.cpp'), (Join-Path $project 'D3DSurfaceMaterials.cpp'), (Join-Path $project 'CameraControllerSystem.cpp'),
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
    '/link', (Join-Path $repo 'external/lua/.build/x64/Debug/Lua.lib'), (Join-Path $repo 'external\enkiTS\.build\x64\Debug\enkiTS.lib'), (Join-Path $repo 'Libs\assimp-vc143-mt.lib'), 'd3d12.lib', 'dxgi.lib', 'd3dcompiler.lib', 'user32.lib')
& cl.exe @compilerArgs
if ($LASTEXITCODE -ne 0) { throw 'Texture tests did not compile.' }
$env:PATH = (Join-Path $project 'dlls') + ';' + $env:PATH
Push-Location $project
try {
    & (Join-Path $output 'TextureLoadingTests.exe') $repo (Join-Path $output 'fixtures')
    if ($LASTEXITCODE -ne 0) { throw 'Texture tests failed.' }
} finally { Pop-Location }
