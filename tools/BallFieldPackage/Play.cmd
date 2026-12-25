@echo off
setlocal
pushd "%~dp0" || exit /b 1
".\Try2.exe" --project "BallField.lsproject" --game "Games/BallField/game.json" --no-hot-reload
set "gameExitCode=%errorlevel%"
popd
exit /b %gameExitCode%
