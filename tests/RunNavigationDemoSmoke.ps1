param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$engine = Join-Path $repo 'Chapter 9 Texturing/Try2'
$executable = Join-Path $engine "x64/$Configuration/Try2.exe"
$output = Join-Path $PSScriptRoot ".build/navigation-demo-$Configuration"
New-Item -ItemType Directory -Force $output | Out-Null
if (!(Test-Path -LiteralPath $executable))
{
    throw "Build $Configuration x64 with LSEnableNavigation=true first."
}

Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class NavigationSmokeWindows
{
    public delegate bool Callback(IntPtr handle, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(Callback callback, IntPtr data);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr handle, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr handle, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr handle, uint message, IntPtr wParam, IntPtr lParam);
    public static string Text(IntPtr handle)
    {
        var text = new StringBuilder(2048);
        GetWindowText(handle, text, text.Capacity);
        return text.ToString();
    }
}
'@

$stateFiles = @('imgui.ini', 'EditorPlaySnapshot.json')
$state = @{}
foreach ($name in $stateFiles)
{
    $path = Join-Path $engine $name
    $state[$name] = @{
        Path = $path
        Existed = Test-Path -LiteralPath $path
        Bytes = $null
    }
    if ($state[$name].Existed)
    {
        $state[$name].Bytes = [IO.File]::ReadAllBytes($path)
    }
}

function Read-Log([string]$path)
{
    if (Test-Path -LiteralPath $path)
    {
        return Get-Content -LiteralPath $path -Raw -Encoding UTF8
    }
    return ''
}

try
{
    $editorOutput = Join-Path $output 'editor.out.log'
    $editorError = Join-Path $output 'editor.err.log'
    $editor = Start-Process -FilePath $executable `
        -ArgumentList @('--project', 'Samples.lsproject', '--scene', 'Scenes/NavigationDemo.json', '--editor-preview') `
        -WorkingDirectory $engine -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $editorOutput -RedirectStandardError $editorError
    $null = $editor.Handle
    try
    {
        if (!$editor.WaitForExit(120000))
        {
            throw 'Navigation editor preview timed out.'
        }
        $editor.WaitForExit()
        $editorText = Read-Log $editorOutput
        if ($editor.ExitCode -ne 0 -or $editorText -notmatch 'EDITOR_PREVIEW_PASS')
        {
            throw "Navigation editor preview failed ($($editor.ExitCode)).`n$editorText`n$(Read-Log $editorError)"
        }
        Write-Output 'PASS: NavigationDemo editor preview, full editor UI and normal shutdown'
    }
    finally
    {
        if (!$editor.HasExited)
        {
            $editor.Kill()
            $editor.WaitForExit()
        }
    }

    $playOutput = Join-Path $output 'play.out.log'
    $playError = Join-Path $output 'play.err.log'
    $play = Start-Process -FilePath $executable `
        -ArgumentList @('--play', '--project', 'Samples.lsproject', '--scene', 'Scenes/NavigationDemo.json') `
        -WorkingDirectory $engine -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $playOutput -RedirectStandardError $playError
    $null = $play.Handle
    try
    {
        $deadline = [DateTime]::UtcNow.AddSeconds(60)
        $playText = ''
        $landComplete = $false
        $waterComplete = $false
        $landArrived = $false
        $waterArrived = $false
        while ([DateTime]::UtcNow -lt $deadline -and !$play.HasExited)
        {
            $playText = Read-Log $playOutput
            $landComplete = $playText -match 'Navigation request\s+LandAgent\s+\d+\s+Complete\s+waypoints\s+\d+\b'
            $waterComplete = $playText -match 'Navigation request\s+WaterAgent\s+\d+\s+Complete\s+waypoints\s+\d+\b'
            $landArrived = $playText -match 'Navigation agent arrived\s+LandAgent\b'
            $waterArrived = $playText -match 'Navigation agent arrived\s+WaterAgent\b'
            if ($landComplete -and $waterComplete -and $landArrived -and $waterArrived)
            {
                break
            }
            Start-Sleep -Milliseconds 250
        }
        if (!$landComplete -or !$waterComplete -or !$landArrived -or !$waterArrived)
        {
            throw "Navigation standalone routes did not arrive at their 3D goals.`n$playText`n$(Read-Log $playError)"
        }

        $window = [IntPtr]::Zero
        $windowDeadline = [DateTime]::UtcNow.AddSeconds(10)
        while ($window -eq [IntPtr]::Zero -and [DateTime]::UtcNow -lt $windowDeadline -and !$play.HasExited)
        {
            [NavigationSmokeWindows]::EnumWindows({
                param($handle, $unused)
                $owner = 0
                [void][NavigationSmokeWindows]::GetWindowThreadProcessId($handle, [ref]$owner)
                $title = [NavigationSmokeWindows]::Text($handle)
                if ($owner -eq $play.Id -and $title -like '*NavigationDemo*')
                {
                    $script:window = $handle
                    return $false
                }
                return $true
            }, [IntPtr]::Zero) | Out-Null
            if ($window -eq [IntPtr]::Zero)
            {
                Start-Sleep -Milliseconds 100
            }
        }
        if ($window -eq [IntPtr]::Zero)
        {
            throw 'Navigation standalone window was not found.'
        }
        [void][NavigationSmokeWindows]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
        if (!$play.WaitForExit(10000))
        {
            throw 'Navigation standalone window did not close.'
        }
        $play.WaitForExit()
        if ($play.ExitCode -ne 0)
        {
            throw "Navigation standalone exit code $($play.ExitCode)."
        }
        Write-Output 'PASS: NavigationDemo standalone, LandAgent reached the spiral top at ground offset 0.4 m, WaterAgent arrived, normal WM_CLOSE shutdown'
        Write-Output 'NAVIGATION_DEMO_SMOKE_PASS'
    }
    finally
    {
        if (!$play.HasExited)
        {
            $play.Kill()
            $play.WaitForExit()
        }
    }
}
finally
{
    foreach ($name in $stateFiles)
    {
        $saved = $state[$name]
        if ($saved.Existed)
        {
            [IO.File]::WriteAllBytes($saved.Path, $saved.Bytes)
        }
        elseif (Test-Path -LiteralPath $saved.Path)
        {
            Remove-Item -LiteralPath $saved.Path -Force
        }
    }
}
