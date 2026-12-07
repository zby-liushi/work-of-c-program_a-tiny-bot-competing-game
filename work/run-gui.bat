@echo off
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "gui.ps1"
if errorlevel 1 pause
