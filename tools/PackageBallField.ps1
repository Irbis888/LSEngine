param(
    [string]$OutputPath
)

$ErrorActionPreference = 'Stop'
$repositoryPath = Split-Path -Parent $PSScriptRoot
$enginePath = Join-Path $repositoryPath 'Chapter 9 Texturing/Try2'
$buildPath = Join-Path $enginePath 'x64/Release'
$packageFilesPath = Join-Path $PSScriptRoot 'BallFieldPackage'
$fontSourcePath = Join-Path $repositoryPath 'IMGUI_works/Assets/Fonts'

if (!$OutputPath) {
    $OutputPath = Join-Path $buildPath 'BallField-win-x64.zip'
}
$archivePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)

$packageFiles = [ordered]@{
    'Try2.exe' = Join-Path $buildPath 'Try2.exe'
    'assimp-vc143-mt.dll' = Join-Path $buildPath 'assimp-vc143-mt.dll'
    'Play.cmd' = Join-Path $packageFilesPath 'Play.cmd'
    'README.md' = Join-Path $packageFilesPath 'README.md'
    'BallField.lsproject' = Join-Path $packageFilesPath 'BallField.lsproject'
    'Assets/Fonts/Roboto-Medium.ttf' = Join-Path $fontSourcePath 'Roboto-Medium.ttf'
    'Licenses/Assimp.txt' = Join-Path $packageFilesPath 'LICENSE-Assimp.txt'
    'Licenses/Roboto.txt' = Join-Path $fontSourcePath 'LICENSE-Roboto.txt'
    'Licenses/Lua.txt' = Join-Path $repositoryPath 'external/lua/LICENSE.txt'
    'Licenses/enkiTS.txt' = Join-Path $repositoryPath 'external/enkiTS/License.txt'
    'Licenses/Tracy.txt' = Join-Path $repositoryPath 'external/tracy/LICENSE'
    'Licenses/Dear-ImGui.txt' = Join-Path $repositoryPath 'IMGUI_works/ThirdParty/imgui/LICENSE.txt'
    'Licenses/ImGuizmo.txt' = Join-Path $repositoryPath 'IMGUI_works/ThirdParty/ImGuizmo/LICENSE'
}

$gameFiles = @(
    'Games/BallField/game.json'
    'Games/BallField/ui.json'
    'Games/BallField/Scenes/BallField.json'
    'Games/BallField/Scripts/BallRoll.lua'
    'Games/BallField/Scripts/Confetti.lua'
    'Games/BallField/Scripts/FieldPlayer.lua'
    'Games/BallField/Scripts/FootballMatch.lua'
    'Games/BallField/Scripts/OpenCharacterShowcase.lua'
    'Games/BallField/Scripts/UIProbe.lua'
    'Games/BallField/Prefabs/Ball.json'
    'Games/BallField/Prefabs/ConfettiBlue.json'
    'Games/BallField/Prefabs/ConfettiRed.json'
    'Scenes/CharacterShowcase.json'
    'Shaders/Debug.hlsl'
    'Shaders/Default.hlsl'
    'Shaders/GeometryPass.hlsl'
    'Shaders/LightingPass.hlsl'
    'Shaders/LightingUtil.hlsl'
    'Shaders/Particle.hlsl'
    'Shaders/ResolvePass.hlsl'
    'Shaders/Sky.hlsl'
    'Shaders/Surface.hlsli'
    'Shaders/SurfaceOutput.hlsli'
    'Shaders/Terrain.hlsl'
    'Shaders/TransparentUnlit.hlsl'
    'Shaders/Unlit.hlsl'
    'Shaders/VertexLit.hlsl'
    'Shaders/VertexLitDepth.hlsl'
    'Shaders/Water.hlsl'
)
foreach ($relativePath in $gameFiles) {
    $packageFiles[$relativePath] = Join-Path $enginePath $relativePath
}

# Scenes refer to these assets by UID, which is stored in each .lsres file.
$sceneAssets = @(
    'Assets/Textures/UI/BallFieldProbe.png'
    'Assets/Textures/UI/BallFieldProbePressed.png'
    'Assets/Imported/Models/baced4d75f62d7cf/negr.obj'
    'Assets/Imported/Models/67fb3e3e3b1a1e3d/diablo3_pose.obj'
    'Assets/Imported/Textures/31c4fe93bb1c3c11.dds'
    'Assets/Imported/Textures/324ade6251f6ada5.dds'
    'Assets/Imported/Textures/4aadf1dff89d976e.dds'
    'Assets/Imported/Textures/8230b2c7fb599f89.dds'
    'Assets/Imported/Textures/a4217aab2fdc260f.dds'
    'Assets/Imported/Textures/d5c17068e6386a0e.dds'
)
foreach ($relativePath in $sceneAssets) {
    $metadataPath = "$relativePath.lsres"
    $packageFiles[$relativePath] = Join-Path $enginePath $relativePath
    $packageFiles[$metadataPath] = Join-Path $enginePath $metadataPath
}

foreach ($packageFile in $packageFiles.GetEnumerator()) {
    if (!(Test-Path -LiteralPath $packageFile.Value -PathType Leaf)) {
        throw "Missing package file '$($packageFile.Key)' at '$($packageFile.Value)'."
    }
    if ($archivePath -eq [IO.Path]::GetFullPath($packageFile.Value)) {
        throw "The output path overlaps package input '$($packageFile.Key)'."
    }
}
if ([IO.Path]::GetExtension($archivePath) -ne '.zip') {
    throw "The output path must end in .zip."
}

$engineExecutable = $packageFiles['Try2.exe']
$buildInfoJson = & $engineExecutable --build-info
if ($LASTEXITCODE -ne 0) {
    throw "Could not read build metadata from '$engineExecutable'."
}
$buildInfo = $buildInfoJson | ConvertFrom-Json
if (!$buildInfo.buildId -or $null -eq $buildInfo.commitSha) {
    throw "Build metadata from '$engineExecutable' is incomplete."
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Directory]::CreateDirectory((Split-Path -Parent $archivePath)) | Out-Null
$temporaryArchive = "$archivePath.$([Guid]::NewGuid().ToString('N')).tmp"
try {
    $zip = [IO.Compression.ZipFile]::Open($temporaryArchive, 'Create')
    try {
        foreach ($packageFile in $packageFiles.GetEnumerator()) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $packageFile.Value, $packageFile.Key, 'Optimal') | Out-Null
        }
        $metadataEntry = $zip.CreateEntry('build-info.json')
        $metadataWriter = [IO.StreamWriter]::new($metadataEntry.Open())
        try {
            $metadataWriter.WriteLine([string]$buildInfoJson)
        } finally {
            $metadataWriter.Dispose()
        }
    } finally {
        $zip.Dispose()
    }
    if ([IO.File]::Exists($archivePath)) {
        [IO.File]::Replace($temporaryArchive, $archivePath, [NullString]::Value)
    } else {
        [IO.File]::Move($temporaryArchive, $archivePath)
    }
} finally {
    [IO.File]::Delete($temporaryArchive)
}

Get-Item -LiteralPath $archivePath
