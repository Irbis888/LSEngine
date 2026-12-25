[CmdletBinding(DefaultParameterSetName = 'Checkout')]
param(
    [Parameter(ParameterSetName = 'Checkout')]
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',

    [Parameter(Mandatory, ParameterSetName = 'ReleaseZip')]
    [Parameter(Mandatory, ParameterSetName = 'ReleaseStartupSmoke')]
    [string]$ZipPath,

    [Parameter(ParameterSetName = 'ReleaseZip')]
    [switch]$RemoveProbeTexture,

    [Parameter(Mandatory, ParameterSetName = 'ReleaseStartupSmoke')]
    [switch]$StartupSmoke
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$gameMode = if ($StartupSmoke) { '--game-startup-smoke' } else { '--game-smoke' }
$gameManifest = 'Games/BallField/game.json'
$gameArguments = @($gameMode, $gameManifest)
$testPackage = $PSCmdlet.ParameterSetName -ne 'Checkout'
if ($testPackage) {
    $archive = Get-Item -LiteralPath $ZipPath
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    $repoPrefix = [IO.Path]::GetFullPath($repo) + [IO.Path]::DirectorySeparatorChar
    if ($tempRoot.StartsWith($repoPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "The release ZIP must be tested outside the repository. Set TEMP to a directory outside '$repo'."
    }

    $output = Join-Path $tempRoot "LSEngine-BallField-$([Guid]::NewGuid().ToString('N'))"
    $workingDirectory = Join-Path $output 'game'
    Expand-Archive -LiteralPath $archive.FullName -DestinationPath $workingDirectory
    $executable = Join-Path $workingDirectory 'Try2.exe'
    $buildInfo = Get-Content -LiteralPath (Join-Path $workingDirectory 'build-info.json') -Raw | ConvertFrom-Json
    $testLabel = "release ZIP $($buildInfo.buildId)"
    $gameArguments += '--project', 'BallField.lsproject', '--no-hot-reload'
    Write-Output "Testing $testLabel in '$workingDirectory'. Logs: '$output'."
    if ($StartupSmoke) {
        $manifest = Get-Content -LiteralPath (Join-Path $workingDirectory $gameManifest) -Raw | ConvertFrom-Json
        $scenePath = $manifest.scene
        if (!$scenePath) {
            throw "The packaged game manifest has no startup scene: '$gameManifest'."
        }
    }
    if ($RemoveProbeTexture) {
        $probeTexture = 'Assets/Textures/UI/BallFieldProbe.png'
        Remove-Item -LiteralPath (Join-Path $workingDirectory $probeTexture)
        Write-Output "Removed '$probeTexture' from this extracted copy."
    }
} else {
    $project = Join-Path $repo 'Chapter 9 Texturing/Try2'
    $output = Join-Path $PSScriptRoot ".build/ball-game-$Configuration"
    $workingDirectory = $output
    $executable = Join-Path $project "x64/$Configuration/Try2.exe"
    $testLabel = $Configuration
    New-Item -ItemType Directory -Force -Path $output | Out-Null
}

$stdoutPath = Join-Path $output 'stdout.log'
$stderrPath = Join-Path $output 'stderr.log'
$diagnosticsRoot = Join-Path $output 'diagnostics'
$previousDiagnosticsRoot = $env:LSENGINE_DIAGNOSTICS_ROOT
try {
    if ($testPackage) {
        $env:LSENGINE_DIAGNOSTICS_ROOT = $diagnosticsRoot
    }
    $process = Start-Process -FilePath $executable -ArgumentList $gameArguments `
        -WorkingDirectory $workingDirectory -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
} finally {
    $env:LSENGINE_DIAGNOSTICS_ROOT = $previousDiagnosticsRoot
}

$null = $process.Handle # Windows PowerShell 5.1 reports no ExitCode unless the handle is opened before exit.
try {
    if (!$process.WaitForExit(45000)) {
        $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
        throw "Game smoke timed out. Logs: '$output'.`n$stderr"
    }
    $process.WaitForExit()
    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
    if ($StartupSmoke) {
        $sceneMarker = "(?m)^GAME_STARTUP_SMOKE_PASS: $([regex]::Escape($scenePath))\r?$"
        $gamePassed = $stdout -match $sceneMarker
    } else {
        $gamePassed = $stdout -match 'GAME_SMOKE_PASS' -and $stdout -match 'UI_SMOKE_PASS'
    }
    if ($process.ExitCode -ne 0 -or !$gamePassed) {
        Write-Output $stdout
        if ($stderr) {
            [Console]::Error.WriteLine($stderr.TrimEnd())
        }
        throw "Game failed (exit code $($process.ExitCode)). Logs: '$output'."
    }
    if ($StartupSmoke) {
        $reportDirectory = Join-Path $diagnosticsRoot 'CrashReports'
        if (!(Test-Path -LiteralPath $reportDirectory -PathType Container) -or
            $stderr -match 'Crash reporter unavailable:') {
            throw "Crash reporting did not initialize. Logs: '$output'."
        }
        if (Get-ChildItem -LiteralPath $reportDirectory -Force) {
            throw "The smoke test generated a crash report in '$reportDirectory'."
        }
        Write-Output "PASS: $testLabel loaded '$scenePath', exited normally with code 0 and generated no crash reports."
        return
    }
    Write-Output "PASS: $testLabel standalone field game, 840 fixed steps, character pushes ball, borders contain bodies, camera fixed, editor disabled"
    Write-Output (($stdout -split "`n" | Where-Object { $_ -match 'GAME_SMOKE_PASS' }) -join "`n")
    Write-Output (($stdout -split "`n" | Where-Object { $_ -match 'UI_SMOKE_PASS' }) -join "`n")
} finally {
    if (!$process.HasExited) {
        $process.Kill()
        $process.WaitForExit()
    }
    $process.Dispose()
}
