@echo off
setlocal
cd /d "%~dp0"

call build.bat
if errorlevel 1 exit /b 1

echo.
echo Running protocol unit tests...
build\test_protocol.exe
if errorlevel 1 (
    echo.
    echo UNIT TESTS FAILED
    exit /b 1
)

echo.
echo All protocol tests passed.
endlocal
