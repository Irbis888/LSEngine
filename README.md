# LSEngine
Today, hereby, we started our funny engine-like piece of software


### RU

Для отображения интерфейса IMGUI

1) Убедитесь, что в LSEngine\Chapter 9 Texturing\Try2\x64\Debug существует файл .imgui_on
2) При запуске приложения включайте/выключайте отображение Imgui на ~

### EN

To display the IMGUI interface

1) Make sure that the .imgui_on file exists in LSEngine\Chapter 9 Texturing\Try2\x64\Debug
2) When starting the application, turn on/off Imgui display on ~

### Projects / Проекты

Сцены, скрипты и ассеты живут в папке проекта (`<Name>.lsproject`), Play открывает игру в отдельном окне.
Scenes, scripts and assets live in a project folder (`<Name>.lsproject`); Play runs the game in a separate window.
See [PROJECTS.md](Chapter%209%20Texturing/Try2/PROJECTS.md).

### Portable Ball Field package

Build `Chapter 9 Texturing/Try2/Try2.sln` in `Release|x64`, then run:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\tools\PackageBallField.ps1"
```

By default the archive is written to `Chapter 9 Texturing/Try2/x64/Release/BallField-win-x64.zip`.
Pass `-OutputPath <path.zip>` to use another location.
Extract the full archive into an empty folder and run `Play.cmd`.
The [tester instructions](tools/BallFieldPackage/README.md) are included in the archive.

For an identified build, pass `/p:LSEngineBuildId=<id>` and `/p:LSEngineCommitSha=<sha>` to MSBuild.
The executable returns its compiled metadata with `--build-info`, and the game ZIP includes those values in `build-info.json`.
Unstamped local builds report `local-unstamped`.
To isolate test reports, set `LSENGINE_DIAGNOSTICS_ROOT` to an absolute directory before starting the game.

### GitHub Actions release builds

The [release workflow](.github/workflows/release.yml) builds `Release|x64` on every branch push.
Pushing a tag matching `lab5-v*` builds that tag's commit and publishes two assets in GitHub Releases.

| Asset | Contents |
| --- | --- |
| `LSEngine-win-x64.zip` | Ball Field, its launcher, dependencies and tester instructions |
| `LSEngine-win-x64-symbols.zip` | The matching linker-produced `Try2.pdb` |

Both ZIPs carry the same `build-info.json`. GitHub Actions uses `<run-id>-<run-attempt>` as the build ID.
The release description lists the build ID, commit SHA and link to that build attempt.
For the lab, use two tags such as `lab5-v1` and `lab5-v2` on different commits with a compiled code change between them.
Keep published tags and assets available for analysing older reports.

To reproduce the build and packaging locally from an x64 Developer PowerShell, run:

```powershell
$buildId = 'local-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
$commitSha = git rev-parse --verify HEAD
msbuild 'Chapter 9 Texturing/Try2/Try2.sln' /m:1 /nodeReuse:false /p:Configuration=Release /p:Platform=x64 /p:PreferredToolArchitecture=x64 "/p:LSEngineBuildId=$buildId" "/p:LSEngineCommitSha=$commitSha"
if ($LASTEXITCODE -ne 0) { throw 'MSBuild failed.' }
powershell.exe -NoProfile -ExecutionPolicy Bypass -File './tools/PackageRelease.ps1' -OutputDirectory './x64/release-check' -BuildId $buildId -CommitSha $commitSha
```
