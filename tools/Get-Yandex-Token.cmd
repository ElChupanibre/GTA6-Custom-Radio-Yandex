@echo off
setlocal
set "SCRIPT=%~dp0yandex-token.ps1"
if "%~1"=="-FindOnly" (
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -FindOnly
) else if "%~1"=="" (
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%"
) else (
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" -Ini "%~f1"
)
echo.
pause
