@echo off
rem Double-click to set up the Logos Blockchain node + UI in Logos Basecamp (Unofficial Windows build).
if not exist "%~dp0Install-LogosBlockchain.ps1" (
  echo.
  echo ERROR: Install-LogosBlockchain.ps1 was not found next to this file.
  echo Please extract the entire ZIP archive first ^(right-click -^> Extract All...^),
  echo then double-click Install-LogosBlockchain.cmd inside the extracted folder.
  echo.
  pause
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-LogosBlockchain.ps1" %*
echo.
pause
