@echo off
setlocal
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\PlantHub-Simulator.ps1" -Stop %*
if errorlevel 1 (
    if "%~1"=="" pause
    exit /b 1
)
