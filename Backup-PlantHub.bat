@echo off
setlocal
if not defined PLATFORMIO_CORE_DIR (
    echo PLATFORMIO_CORE_DIR is not set. See docs\DEVELOPMENT.md.
    if "%~1"=="" pause
    exit /b 1
)
if not exist "%PLATFORMIO_CORE_DIR%\penv\Scripts\python.exe" (
    echo PlatformIO Python was not found. See docs\DEVELOPMENT.md.
    if "%~1"=="" pause
    exit /b 1
)
"%PLATFORMIO_CORE_DIR%\penv\Scripts\python.exe" "%~dp0tools\PlantHub-Esptool.py" backup %*
set "backup_result=%errorlevel%"
if "%~1"=="" pause
exit /b %backup_result%
