@echo off
setlocal
cd /d "%~dp0"

if not exist build\tftp_server.exe call build.bat
if errorlevel 1 exit /b 1
if not exist data\root mkdir data\root

echo Starting TFTP server on UDP 69, root = data\root
echo Press Ctrl+C to stop.
build\tftp_server.exe --port 69 --root data\root %*
endlocal
