@echo off
setlocal
cd /d "%~dp0"

if not exist build mkdir build

set CFLAGS=-std=c99 -O2 -Wall -Wextra -Werror -Iinclude
set COMMON=src\util.c src\udp.c src\protocol.c src\store.c src\session.c
set LIBS=-lws2_32

echo [1/3] Building TFTP server...
gcc %CFLAGS% %COMMON% src\server.c -o build\tftp_server.exe %LIBS%
if errorlevel 1 goto fail

echo [2/3] Building TFTP client...
gcc %CFLAGS% %COMMON% src\client.c -o build\tftp_cli.exe %LIBS%
if errorlevel 1 goto fail

echo [3/3] Building protocol tests...
gcc %CFLAGS% tests\test_protocol.c src\protocol.c src\util.c -o build\test_protocol.exe %LIBS%
if errorlevel 1 goto fail

echo.
echo Build OK. Artifacts in build\
echo   Server: run_server.bat
echo   Client: run_client.bat
goto end

:fail
echo.
echo Build FAILED. Check MinGW-w64 (gcc) in PATH.
exit /b 1

:end
endlocal
