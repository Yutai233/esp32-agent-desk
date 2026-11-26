@echo off
setlocal
chcp 65001 >nul
where python.exe >nul 2>&1
if errorlevel 1 (
    where py.exe >nul 2>&1
    if errorlevel 1 (
        echo Python 3 not found. Install Python and add it to PATH.
        pause
        exit /b 1
    )
    py -3 -u "%~dp0preview\watch.py" %*
) else (
    python -u "%~dp0preview\watch.py" %*
)
if errorlevel 1 (
    pause
    exit /b 1
)
