@echo off
chcp 65001 >nul
cd /d "%~dp0"
set "NODE=node"
where node >nul 2>nul
if errorlevel 1 set "NODE=%USERPROFILE%\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\node\bin\node.exe"
if not exist "%NODE%" (
  echo Node.js not found. Install Node.js or edit NODE in this file.
  pause
  exit /b 1
)
echo Starting PvP Arena server...
echo Close this window to stop the server.
"%NODE%" server.js
pause
