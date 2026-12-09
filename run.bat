@echo off
setlocal
cd /d "%~dp0"

if not exist "build\http_server.exe" (
    echo Building IOCP Server...
    cmake -B build
    if errorlevel 1 (
        echo CMake configure failed.
        pause
        exit /b 1
    )
    cmake --build build
    if errorlevel 1 (
        echo Build failed.
        pause
        exit /b 1
    )
)

echo Starting IOCP Server on http://localhost:8080 ...
start "" "http://localhost:8080"
"build\http_server.exe"
pause
