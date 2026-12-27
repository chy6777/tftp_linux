@echo off
setlocal
cd /d "%~dp0"

if not exist build\tftp_cli.exe call build.bat
if errorlevel 1 exit /b 1

if "%~1"=="" (
    build\tftp_cli.exe --help
    exit /b 1
)

build\tftp_cli.exe %*
endlocal
