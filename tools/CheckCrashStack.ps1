param(
    [Parameter(Mandatory)]
    [string]$DumpPath,

    [Parameter(Mandatory)]
    [string]$ExePath,

    [Parameter(Mandatory)]
    [string]$PdbPath,

    [Parameter(Mandatory)]
    [string]$ExpectedFunction,

    [Parameter(Mandatory)]
    [string]$ExpectedFile,

    [Parameter(Mandatory)]
    [ValidateRange(1, [int]::MaxValue)]
    [int]$ExpectedLine
)

$ErrorActionPreference = 'Stop'
$inputFiles = foreach ($path in $DumpPath, $ExePath, $PdbPath) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Input file is missing: '$path'."
    }
    (Get-Item -LiteralPath $path).FullName
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Visual Studio or Build Tools with the Desktop development with C++ workload is required.'
}
$vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vsPath) {
    throw 'Could not find a Visual Studio installation with the native x64 C++ toolchain.'
}
$vcvarsPath = Join-Path $vsPath 'VC/Auxiliary/Build/vcvars64.bat'
$buildDirectory = Join-Path ([IO.Path]::GetTempPath()) "LSEngine-StackCheck-$([Guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $buildDirectory | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'CrashStackCheck.cpp') -Destination $buildDirectory
    @'
@echo off
call "%LSENGINE_STACKCHECK_VCVARS%" >nul
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++20 /EHsc /W4 CrashStackCheck.cpp /Fe:CrashStackCheck.exe
exit /b %errorlevel%
'@ | Set-Content -LiteralPath (Join-Path $buildDirectory 'BuildAnalyzer.cmd') -Encoding Ascii

    $build = [Diagnostics.ProcessStartInfo]::new()
    $build.FileName = $env:ComSpec
    $build.Arguments = '/d /c BuildAnalyzer.cmd'
    $build.WorkingDirectory = $buildDirectory
    $build.UseShellExecute = $false
    $build.CreateNoWindow = $true
    $build.EnvironmentVariables['LSENGINE_STACKCHECK_VCVARS'] = $vcvarsPath
    $compiler = [Diagnostics.Process]::Start($build)
    try {
        $compiler.WaitForExit()
        if ($compiler.ExitCode -ne 0) {
            throw "Crash stack analyzer build failed with exit code $($compiler.ExitCode)."
        }
    } finally {
        $compiler.Dispose()
    }

    & (Join-Path $buildDirectory 'CrashStackCheck.exe') @inputFiles $ExpectedFunction $ExpectedFile $ExpectedLine
    $analyzerExit = $LASTEXITCODE
} finally {
    foreach ($fileName in 'BuildAnalyzer.cmd', 'CrashStackCheck.cpp', 'CrashStackCheck.obj', 'CrashStackCheck.exe') {
        [IO.File]::Delete((Join-Path $buildDirectory $fileName))
    }
    [IO.Directory]::Delete($buildDirectory)
}
exit $analyzerExit
